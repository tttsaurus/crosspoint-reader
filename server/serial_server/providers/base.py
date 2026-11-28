from abc import ABC, abstractmethod
from ..schemas import Book, ChapterContent


class ProviderError(Exception):
    def __init__(self, code: str, message: str, retryable: bool = False):
        self.code, self.message, self.retryable = code, message[:256], retryable
        super().__init__(self.message)


class Provider(ABC):
    name = "provider"
    configured = True

    @abstractmethod
    def capabilities(self) -> dict: ...

    @abstractmethod
    def get_book(self, provider_ref: str) -> Book: ...

    @abstractmethod
    def get_chapter(self, provider_ref: str, chapter_id: str) -> ChapterContent: ...
