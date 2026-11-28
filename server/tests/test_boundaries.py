import hashlib
import io
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from fastapi.testclient import TestClient
from serial_server.app import create_app
from serial_server.config import Settings
from serial_server.providers.fixture import FixtureProvider
from serial_server.providers.disabled import DisabledProvider
from serial_server.schemas import Book, Chapter
from serial_server.store import Store
from serial_server.packager import package_chapter


def paired(tmp_path, provider=None):
    settings = Settings(data_dir=tmp_path)
    db = Store(tmp_path, settings.max_cache_bytes)
    token = db.create_token('test')
    return create_app(settings, provider or FixtureProvider()), db, {'Authorization': f'Bearer {token}'}


def test_request_auth_limits_and_error_shape(tmp_path):
    app, db, headers = paired(tmp_path)
    with TestClient(app) as client:
        assert client.get('/v1/capabilities').status_code == 401
        assert client.post('/v1/imports', headers=headers, content=b'x' * 8193).status_code == 413
        assert client.post('/v1/imports', headers=headers, content=(x for x in [b'x' * 4000, b'x' * 4193])).status_code == 413
        result = client.post('/v1/imports', headers=headers, json={'provider_ref': 'http://127.0.0.1/secret'})
        assert result.status_code == 400
        assert result.json()['error']['code'] == 'INVALID_IMPORT'
        assert client.get('/v1/search', headers=headers).status_code == 501


def test_directory_paging_and_snapshot_rejection(tmp_path):
    app, db, headers = paired(tmp_path)
    book = Book(book_id='fixture:large', title='book', chapters=[Chapter(chapter_id=str(i), ordinal=999, title='字' * 80) for i in range(70)])
    db.upsert_book(book, 'revision-a')
    with TestClient(app) as client:
        first = client.get('/v1/books/fixture:large/chapters', headers=headers).json()
        assert len(first['items']) == 32
        assert first['items'][0]['ordinal'] == 1
        second = client.get('/v1/books/fixture:large/chapters', headers=headers, params={'cursor': first['next_cursor'], 'revision': 'revision-a'})
        assert second.json()['items'][0]['ordinal'] == 33
        db.upsert_book(book, 'revision-b')
        expired = client.get('/v1/books/fixture:large/chapters', headers=headers, params={'cursor': first['next_cursor'], 'revision': 'revision-a'})
        assert expired.status_code == 409
        assert expired.json()['error']['code'] == 'SNAPSHOT_EXPIRED'


def test_offline_provider_retains_cached_artifact(tmp_path):
    app, db, headers = paired(tmp_path, DisabledProvider())
    book = Book(book_id='fixture:demo', title='book', chapters=[Chapter(chapter_id='1', ordinal=1, title='one')])
    db.upsert_book(book, 'revision')
    db.add_shelf(book.book_id)
    data, revision, digest, text_bytes = package_chapter(book.book_id, '1', book.title, 'one', 'cached text')
    db.put_artifact(book.book_id, '1', revision, data, digest, text_bytes)
    with TestClient(app) as client:
        result = client.post('/v1/books/fixture:demo/prepare', headers=headers, json={'chapter_id':'1'})
        assert result.status_code == 200 and result.json()['state'] == 'ready'
        response = client.get(result.json()['artifacts'][0]['path'], headers=headers)
        assert response.content == data and hashlib.sha256(response.content).hexdigest() == digest
        assert client.get(result.json()['artifacts'][0]['path'], headers={**headers, 'If-None-Match': response.headers['etag']}).status_code == 304
        assert client.post('/v1/imports', headers=headers, json={'provider_ref': '123'}).status_code == 503
        assert client.get('/v1/books/fixture:demo', headers=headers).status_code == 200


def test_shelf_replay_and_progress_concurrent_monotonicity(tmp_path):
    app, db, headers = paired(tmp_path)
    book = Book(book_id='b', title='book', chapters=[Chapter(chapter_id='1', ordinal=1, title='one')])
    db.upsert_book(book, 'rev')
    with TestClient(app) as client:
        op = {**headers, 'X-Operation-ID':'add-1'}
        assert client.put('/v1/shelf/items/b', headers=op).json()['applied']
        assert not client.put('/v1/shelf/items/b', headers=op).json()['applied']
        assert client.delete('/v1/shelf/items/b', headers=op).status_code == 409
        assert client.delete('/v1/shelf/items/b', headers={**headers, 'X-Operation-ID':'remove-1'}).status_code == 200
        assert client.get('/v1/shelf', headers=headers).json()['items'] == []
    with ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(lambda n: db.save_progress('d', 'b', n, {'sequence':n}), range(50)))
    assert db.save_progress('d', 'b', 1, {}) == (49, False)


def test_cache_quota_keeps_newest_and_is_bounded(tmp_path):
    data, revision, digest, text_bytes = package_chapter('b', '1', 'book', 'one', 'x' * 3000)
    db = Store(tmp_path, len(data) + 100)
    db.put_artifact('b', '1', revision, data, digest, text_bytes)
    newer, rev2, digest2, n2 = package_chapter('b', '2', 'book', 'two', 'y' * 3000)
    db.put_artifact('b', '2', rev2, newer, digest2, n2)
    assert db.artifact(digest) is None
    assert db.artifact(digest2).read_bytes() == newer
    assert db._cache_bytes() <= db.quota_bytes


def test_refresh_rejects_reordered_directory_without_destroying_snapshot(tmp_path):
    from serial_server.app import _validate_directory_extension
    from serial_server.providers.base import ProviderError
    import pytest
    db = Store(tmp_path, 1024 * 1024)
    original = Book(book_id='b', title='book', chapters=[Chapter(chapter_id=str(i), ordinal=i, title=str(i)) for i in range(1, 4)])
    db.upsert_book(original, 'old')
    extended = Book(book_id='b', title='book', chapters=original.chapters + [Chapter(chapter_id='4', ordinal=4, title='4')])
    _validate_directory_extension(db, extended)
    reordered = Book(book_id='b', title='book', chapters=list(reversed(original.chapters)))
    with pytest.raises(ProviderError) as error: _validate_directory_extension(db, reordered)
    assert error.value.code == 'UPSTREAM_DIRECTORY_CHANGED'
    assert db.book_metadata('b')['directory_revision'] == 'old'
