from ..schemas import Book, Chapter, ChapterContent
from .base import Provider


class FixtureProvider(Provider):
    name = "fixture"

    def capabilities(self) -> dict:
        return {"configured": True, "search": False, "import": True}

    def get_book(self, provider_ref: str) -> Book:
        if provider_ref not in ("fixture:demo", "demo"):
            raise KeyError(provider_ref)
        return Book(book_id="fixture:demo", title="Fixture Novel", author="CrossPoint", chapters=[
            Chapter(chapter_id=f"{i}", ordinal=i, title=f"Chapter {i}")
            for i in range(1, 13)
        ])

    def get_chapter(self, provider_ref: str, chapter_id: str) -> ChapterContent:
        book = self.get_book(provider_ref)
        chapter = next((c for c in book.chapters if c.chapter_id == chapter_id), None)
        if chapter is None: raise KeyError(chapter_id)
        i = int(chapter_id)
        return ChapterContent(chapter_id=chapter_id, title=chapter.title, text=("这是用于测试离线阅读的章节。 " * 20) + f"\n\nFixture paragraph {i}.")
