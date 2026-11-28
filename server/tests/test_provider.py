import httpx
import pytest
from serial_server.providers.fanqie import FanqieApiProvider
from serial_server.providers.base import ProviderError
from serial_server.schemas import ChapterContent


def test_actual_wrapper_routes_and_long_chapter():
    seen = []
    def handler(request):
        seen.append(request.url.path)
        if request.url.path == '/api/book/123':
            return httpx.Response(200, json={'title': '书', 'author': '人', 'abstract': '简介', 'chapters': [{'chapter_id': '456', 'title': '第一章'}]})
        return httpx.Response(200, json={'title': '第一章', 'content': '正文' * 3000})
    provider = FanqieApiProvider('http://wrapper.local')
    provider.client.close()
    provider.client = httpx.Client(transport=httpx.MockTransport(handler))
    book = provider.get_book('fanqie:123')
    assert book.chapters[0].ordinal == 1
    assert book.description == '简介'
    assert len(provider.get_chapter('fanqie:123', '456').text) == 6000
    assert seen == ['/api/book/123', '/api/chapter/456']
    provider.client.close()


@pytest.mark.parametrize('payload', [{'error': 'expired'}, {'content': ''}, []])
def test_provider_error_payload_is_unavailable(payload):
    provider = FanqieApiProvider('http://wrapper.local')
    provider.client.close()
    provider.client = httpx.Client(transport=httpx.MockTransport(lambda req: httpx.Response(200, json=payload)))
    with pytest.raises(ProviderError): provider.get_chapter('123', '456')
    provider.client.close()


def test_chapter_schema_accepts_realistic_length():
    assert len(ChapterContent(chapter_id='x', title='t', text='字' * 10000).text) == 10000
