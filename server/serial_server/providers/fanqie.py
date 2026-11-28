"""Narrow HTTP adapter for a separately deployed fanqie-api service."""
import json
import re
import time
import httpx
from ..schemas import Book, Chapter, ChapterContent
from .base import Provider, ProviderError


class FanqieApiProvider(Provider):
    name = "fanqie-api"

    def __init__(self, base_url: str, token: str | None = None):
        if not base_url.startswith("http://") and not base_url.startswith("https://"):
            raise ValueError("provider URL must use http(s)")
        self.base_url = base_url.rstrip("/")
        self.token = token
        self.client = httpx.Client(timeout=httpx.Timeout(10.0, connect=3.0), follow_redirects=False, limits=httpx.Limits(max_connections=2))

    def capabilities(self) -> dict:
        return {"configured": True, "search": False, "import": True}

    def _get_json(self, path: str, byte_limit: int, headers: dict):
        deadline = time.monotonic() + 10.0
        try:
            with self.client.stream("GET", f"{self.base_url}{path}", headers=headers) as response:
                if response.status_code in (401,403):
                    raise ProviderError("CONTENT_UNAVAILABLE", "Provider denied access to this content")
                if response.status_code == 404:
                    raise ProviderError("NOT_FOUND", "Provider book or chapter was not found")
                response.raise_for_status()
                body = bytearray()
                for chunk in response.iter_bytes():
                    if time.monotonic() >= deadline:
                        raise ProviderError("PROVIDER_UNAVAILABLE", "Provider response exceeded its time budget", True)
                    if len(chunk) > byte_limit - len(body):
                        raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider response exceeds configured limit")
                    body.extend(chunk)
                    if len(body) > byte_limit:
                        raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider response exceeds configured limit")
            if time.monotonic() >= deadline:
                raise ProviderError("PROVIDER_UNAVAILABLE", "Provider response exceeded its time budget", True)
            return json.loads(body)
        except ProviderError:
            raise
        except (httpx.HTTPError, ValueError, json.JSONDecodeError) as exc:
            raise ProviderError("PROVIDER_UNAVAILABLE", "Provider request failed or returned malformed data", True) from exc

    def get_book(self, provider_ref: str) -> Book:
        ref = provider_ref.removeprefix("fanqie:")
        if not re.fullmatch(r"[0-9]{1,64}", ref):
            raise ProviderError("INVALID_IMPORT", "Expected a Fanqie numeric book ID")
        headers = {"Authorization": f"Bearer {self.token}"} if self.token else {}
        try:
            raw = self._get_json(f"/api/book/{ref}",2*1024*1024,headers)
            if not isinstance(raw, dict) or raw.get("error"):
                raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider returned an error payload")
            chapters = raw.get("chapters")
            if not isinstance(chapters, list) or not chapters:
                raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider returned no chapters")
            result = Book(book_id=f"fanqie:{ref}", title=raw["title"], author=raw.get("author", ""), description=raw.get("abstract", ""), chapters=[
                Chapter(chapter_id=str(item["chapter_id"]), ordinal=i, title=str(item["title"]))
                for i, item in enumerate(chapters, start=1)
            ])
            return result
        except ProviderError:
            raise
        except (httpx.HTTPError, ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
            raise ProviderError("PROVIDER_UNAVAILABLE", "Provider request failed or returned malformed data", True) from exc

    def get_chapter(self, provider_ref: str, chapter_id: str) -> ChapterContent:
        ref = provider_ref.removeprefix("fanqie:")
        if not re.fullmatch(r"[0-9]{1,64}", ref) or not re.fullmatch(r"[A-Za-z0-9._:-]{1,64}", chapter_id):
            raise ProviderError("INVALID_IMPORT", "Invalid provider book or chapter ID")
        headers = {"Authorization": f"Bearer {self.token}"} if self.token else {}
        try:
            raw = self._get_json(f"/api/chapter/{chapter_id}",300*1024,headers)
            if not isinstance(raw, dict) or raw.get("error") or not raw.get("content"):
                raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider returned empty or invalid chapter text")
            return ChapterContent(chapter_id=chapter_id, title=str(raw.get("title", "")), text=str(raw["content"]))
        except ProviderError: raise
        except (httpx.HTTPError, ValueError, KeyError, TypeError) as exc:
            raise ProviderError("PROVIDER_UNAVAILABLE", "Provider chapter request failed", True) from exc
