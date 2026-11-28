"""SQLite metadata and immutable content-addressed artifact persistence."""
from datetime import datetime, timezone
from hashlib import sha256
import json
from pathlib import Path
import secrets
import sqlite3
import threading
from functools import wraps


def locked(method):
    @wraps(method)
    def call(self, *args, **kwargs):
        with self.lock:
            return method(self, *args, **kwargs)
    return call


def _stamp() -> str:
    return datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")


class Store:
    def __init__(self, root: Path, quota_bytes: int):
        self.root = root
        self.db_path = root / "serial.sqlite3"
        self.artifacts = root / "artifacts"
        self.artifacts.mkdir(parents=True, exist_ok=True)
        self.quota_bytes = quota_bytes
        self.lock = threading.RLock()
        with self.connect() as db:
            db.executescript("""
            PRAGMA journal_mode=WAL;
            PRAGMA foreign_keys=ON;
            CREATE TABLE IF NOT EXISTS tokens(token_hash TEXT PRIMARY KEY, label TEXT NOT NULL, created_at TEXT NOT NULL, revoked INTEGER NOT NULL DEFAULT 0);
            CREATE TABLE IF NOT EXISTS books(book_id TEXT PRIMARY KEY, title TEXT NOT NULL, author TEXT NOT NULL, description TEXT NOT NULL, directory_revision TEXT NOT NULL, checked_at TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS chapters(book_id TEXT NOT NULL, chapter_id TEXT NOT NULL, ordinal INTEGER NOT NULL, title TEXT NOT NULL, PRIMARY KEY(book_id,chapter_id), FOREIGN KEY(book_id) REFERENCES books(book_id) ON DELETE CASCADE);
            CREATE TABLE IF NOT EXISTS chapter_text(book_id TEXT NOT NULL, chapter_id TEXT NOT NULL, title TEXT NOT NULL, text TEXT NOT NULL, fetched_at TEXT NOT NULL, PRIMARY KEY(book_id,chapter_id));
            CREATE TABLE IF NOT EXISTS artifacts(book_id TEXT NOT NULL, chapter_id TEXT NOT NULL, content_revision TEXT NOT NULL, digest TEXT NOT NULL, bytes INTEGER NOT NULL, text_bytes INTEGER NOT NULL, created_at TEXT NOT NULL, PRIMARY KEY(book_id,chapter_id,content_revision));
            CREATE TABLE IF NOT EXISTS shelf(book_id TEXT PRIMARY KEY, added_at TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS shelf_ops(operation_id TEXT PRIMARY KEY, book_id TEXT NOT NULL, desired INTEGER NOT NULL, applied_at TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS jobs(job_id TEXT PRIMARY KEY, kind TEXT NOT NULL, book_id TEXT, state TEXT NOT NULL, result TEXT NOT NULL, error TEXT, created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS progress(device_id TEXT NOT NULL, book_id TEXT NOT NULL, sequence INTEGER NOT NULL, payload TEXT NOT NULL, PRIMARY KEY(device_id,book_id));
            CREATE INDEX IF NOT EXISTS jobs_created ON jobs(created_at);
            """)

    def connect(self):
        db = sqlite3.connect(self.db_path, timeout=5.0, check_same_thread=False)
        db.row_factory = sqlite3.Row
        return db

    def create_token(self, label: str) -> str:
        token = secrets.token_urlsafe(32)
        with self.connect() as db:
            db.execute("INSERT INTO tokens(token_hash,label,created_at) VALUES(?,?,?)", (sha256(token.encode()).hexdigest(), label[:64], _stamp()))
        return token

    def valid_token(self, token: str | None) -> bool:
        if not token:
            return False
        with self.connect() as db:
            return db.execute("SELECT 1 FROM tokens WHERE token_hash=? AND revoked=0", (sha256(token.encode()).hexdigest(),)).fetchone() is not None

    def revoke_token(self, token: str) -> bool:
        with self.connect() as db:
            cur = db.execute("UPDATE tokens SET revoked=1 WHERE token_hash=?", (sha256(token.encode()).hexdigest(),))
            return cur.rowcount > 0

    def upsert_book(self, book, revision: str):
        with self.connect() as db:
            db.execute("INSERT INTO books VALUES(?,?,?,?,?,?) ON CONFLICT(book_id) DO UPDATE SET title=excluded.title,author=excluded.author,description=excluded.description,directory_revision=excluded.directory_revision,checked_at=excluded.checked_at", (book.book_id, book.title, book.author, book.description, revision, _stamp()))
            db.execute("DELETE FROM chapters WHERE book_id=?", (book.book_id,))
            db.executemany("INSERT INTO chapters VALUES(?,?,?,?)", [(book.book_id, c.chapter_id, c.ordinal, c.title) for c in book.chapters])

    def get_book(self, book_id: str):
        with self.connect() as db:
            row = db.execute("SELECT * FROM books WHERE book_id=?", (book_id,)).fetchone()
            if not row: return None
            chapters = db.execute("SELECT chapter_id,ordinal,title FROM chapters WHERE book_id=? ORDER BY ordinal", (book_id,)).fetchall()
        return row, chapters

    def book_metadata(self, book_id: str):
        with self.connect() as db:
            return db.execute("SELECT * FROM books WHERE book_id=?", (book_id,)).fetchone()

    def chapter_count(self, book_id: str) -> int:
        with self.connect() as db:
            return db.execute("SELECT COUNT(*) FROM chapters WHERE book_id=?", (book_id,)).fetchone()[0]

    def chapter_page(self, book_id: str, offset: int, limit: int):
        with self.connect() as db:
            return db.execute("SELECT chapter_id,ordinal,title FROM chapters WHERE book_id=? ORDER BY ordinal LIMIT ? OFFSET ?", (book_id,limit,offset)).fetchall()

    def chapter_batch(self, book_id: str, ordinal: int, limit: int):
        with self.connect() as db:
            return db.execute("SELECT chapter_id,ordinal,title FROM chapters WHERE book_id=? AND ordinal>=? ORDER BY ordinal LIMIT ?", (book_id,ordinal,limit)).fetchall()

    def chapter(self, book_id: str, chapter_id: str):
        with self.connect() as db:
            return db.execute("SELECT c.*,b.title AS book_title FROM chapters c JOIN books b USING(book_id) WHERE book_id=? AND chapter_id=?", (book_id,chapter_id)).fetchone()

    @locked
    def put_chapter_text(self, book_id: str, chapter_id: str, title: str, text: str):
        with self.connect() as db:
            db.execute("INSERT OR REPLACE INTO chapter_text VALUES(?,?,?,?,?)", (book_id,chapter_id,title,text,_stamp()))
        self._evict_to_quota(protected_text=(book_id,chapter_id))
        if self._cache_bytes() > self.quota_bytes:
            with self.connect() as db: db.execute("DELETE FROM chapter_text WHERE book_id=? AND chapter_id=?", (book_id,chapter_id))
            raise OSError("host cache quota is exhausted")

    def get_chapter_text(self, book_id: str, chapter_id: str):
        with self.connect() as db:
            return db.execute("SELECT title,text FROM chapter_text WHERE book_id=? AND chapter_id=?", (book_id,chapter_id)).fetchone()

    @locked
    def put_artifact(self, book_id: str, chapter_id: str, revision: str, data: bytes, digest: str, text_bytes: int):
        if sha256(data).hexdigest() != digest:
            raise ValueError("artifact digest mismatch")
        path = self.artifacts / digest[:2] / f"{digest}.epub"
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists():
            temp = path.with_suffix(".tmp")
            with temp.open("wb") as stream:
                stream.write(data); stream.flush()
            temp.replace(path)
        with self.connect() as db:
            db.execute("INSERT OR REPLACE INTO artifacts VALUES(?,?,?,?,?,?,?)", (book_id, chapter_id, revision, digest, len(data), text_bytes, _stamp()))
        self._evict_to_quota(digest)
        total = self._cache_bytes()
        if total > self.quota_bytes:
            with self.connect() as db:
                db.execute("DELETE FROM artifacts WHERE digest=?", (digest,))
            path.unlink(missing_ok=True)
            raise OSError("artifact cache quota is exhausted")
        return path

    def artifact(self, digest: str):
        if len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest): return None
        path = self.artifacts / digest[:2] / f"{digest}.epub"
        return path if path.is_file() else None

    def artifact_row(self, book_id: str, chapter_id: str, revision: str):
        with self.connect() as db:
            return db.execute("SELECT * FROM artifacts WHERE book_id=? AND chapter_id=? AND content_revision=?", (book_id,chapter_id,revision)).fetchone()

    def all_artifacts(self, book_id: str):
        with self.connect() as db:
            return db.execute("SELECT * FROM artifacts WHERE book_id=? ORDER BY created_at DESC", (book_id,)).fetchall()

    def latest_artifact(self, book_id: str, chapter_id: str):
        with self.connect() as db:
            return db.execute("SELECT * FROM artifacts WHERE book_id=? AND chapter_id=? ORDER BY created_at DESC LIMIT 1", (book_id,chapter_id)).fetchone()

    def enforce_quota(self):
        self._evict_to_quota()

    def _evict_to_quota(self, protected_digest: str | None = None, protected_text: tuple[str,str] | None = None):
        return self._prune_cache(protected_digest, protected_text)

    def _cache_bytes(self):
        with self.connect() as db:
            text_bytes = db.execute("SELECT COALESCE(SUM(length(CAST(text AS BLOB))),0) FROM chapter_text").fetchone()[0]
        artifact_bytes = sum(p.stat().st_size for p in self.artifacts.glob("*/*.epub"))
        return text_bytes + artifact_bytes

    @locked
    def _prune_cache(self, protected_digest: str | None = None, protected_text: tuple[str,str] | None = None):
        with self.connect() as db:
            text_rows = db.execute("SELECT book_id,chapter_id,length(CAST(text AS BLOB)) AS bytes FROM chapter_text ORDER BY fetched_at ASC").fetchall()
        for row in text_rows:
            if self._cache_bytes() <= self.quota_bytes: break
            if protected_text == (row["book_id"],row["chapter_id"]): continue
            with self.connect() as db: db.execute("DELETE FROM chapter_text WHERE book_id=? AND chapter_id=?", (row["book_id"],row["chapter_id"]))
        files = sorted(self.artifacts.glob("*/*.epub"), key=lambda p: p.stat().st_mtime)
        for path in files:
            if self._cache_bytes() <= self.quota_bytes: break
            digest = path.stem
            if digest == protected_digest: continue
            with self.connect() as db:
                db.execute("DELETE FROM artifacts WHERE digest=?", (digest,))
            size = path.stat().st_size
            path.unlink(missing_ok=True)
        with self.connect() as db: db.execute("PRAGMA wal_checkpoint(PASSIVE)")

    def add_shelf(self, book_id: str):
        with self.connect() as db: db.execute("INSERT OR IGNORE INTO shelf VALUES(?,?)", (book_id,_stamp()))

    def remove_shelf(self, book_id: str):
        with self.connect() as db: db.execute("DELETE FROM shelf WHERE book_id=?", (book_id,))

    @locked
    def apply_shelf_operation(self, operation_id: str, book_id: str, desired: bool):
        with self.connect() as db:
            prior = db.execute("SELECT book_id,desired FROM shelf_ops WHERE operation_id=?", (operation_id,)).fetchone()
            if prior:
                if prior["book_id"] != book_id or bool(prior["desired"]) != desired:
                    raise ValueError("operation ID was reused with different content")
                return False
            if desired: db.execute("INSERT OR IGNORE INTO shelf VALUES(?,?)", (book_id,_stamp()))
            else: db.execute("DELETE FROM shelf WHERE book_id=?", (book_id,))
            db.execute("INSERT INTO shelf_ops VALUES(?,?,?,?)", (operation_id,book_id,int(desired),_stamp()))
            return True

    def shelf_revision(self):
        digest = sha256()
        with self.connect() as db:
            for row in db.execute("SELECT b.book_id,b.title,b.author,b.checked_at,s.added_at FROM shelf s JOIN books b USING(book_id) ORDER BY s.added_at,b.book_id"):
                digest.update(json.dumps(tuple(row), ensure_ascii=False, separators=(",", ":")).encode())
                digest.update(b"\n")
        return digest.hexdigest()

    def shelf_page(self, offset: int, limit: int):
        with self.connect() as db:
            return db.execute("SELECT b.* FROM shelf s JOIN books b USING(book_id) ORDER BY s.added_at,b.book_id LIMIT ? OFFSET ?", (limit,offset)).fetchall()

    @locked
    def save_progress(self, device_id: str, book_id: str, sequence: int, payload: dict):
        with self.connect() as db:
            db.execute("BEGIN IMMEDIATE")
            row = db.execute("SELECT sequence FROM progress WHERE device_id=? AND book_id=?", (device_id,book_id)).fetchone()
            if row and sequence <= row[0]: return row[0], False
            db.execute("INSERT INTO progress VALUES(?,?,?,?) ON CONFLICT(device_id,book_id) DO UPDATE SET sequence=excluded.sequence,payload=excluded.payload", (device_id,book_id,sequence,json.dumps(payload,separators=(",",":"))))
            return sequence, True
