from datetime import datetime, timezone
from typing import Literal
from pydantic import BaseModel, ConfigDict, Field, field_validator


def now_utc() -> datetime:
    return datetime.now(timezone.utc)


class StrictModel(BaseModel):
    model_config = ConfigDict(extra="forbid", str_max_length=1024)


class Chapter(StrictModel):
    chapter_id: str = Field(min_length=1, max_length=64, pattern=r"^[A-Za-z0-9._:-]+$")
    ordinal: int = Field(ge=0, le=2_147_483_647)
    title: str = Field(max_length=256)

    @field_validator("title")
    @classmethod
    def title_byte_limit(cls, value): return validate_utf8_bytes(value, 256, "title")


class Book(StrictModel):
    book_id: str = Field(min_length=1, max_length=64, pattern=r"^[A-Za-z0-9._:-]+$")
    title: str = Field(max_length=256)
    author: str = Field(default="", max_length=256)
    description: str = Field(default="", max_length=1024)
    chapters: list[Chapter] = Field(min_length=1, max_length=100_000)

    @field_validator("chapters")
    @classmethod
    def ordered_directory(cls, value):
        if len({chapter.chapter_id for chapter in value}) != len(value):
            raise ValueError("directory has duplicate chapter IDs")
        return [chapter.model_copy(update={"ordinal": index}) for index, chapter in enumerate(value, 1)]

    @field_validator("title", "author")
    @classmethod
    def metadata_byte_limit(cls, value): return validate_utf8_bytes(value, 256, "metadata")

    @field_validator("description")
    @classmethod
    def description_byte_limit(cls, value): return validate_utf8_bytes(value, 1024, "description")


class ChapterContent(StrictModel):
    chapter_id: str = Field(min_length=1, max_length=64)
    title: str = Field(max_length=256)
    text: str = Field(min_length=1, max_length=262_144)


def validate_utf8_bytes(value: str, limit: int, field: str) -> str:
    if any(ord(c) < 32 and not (field == "description" and c in "\n\r\t") for c in value):
        raise ValueError(f"{field} contains control characters")
    if len(value.encode("utf-8")) > limit:
        raise ValueError(f"{field} exceeds {limit} UTF-8 bytes")
    return value


class ChapterSummary(StrictModel):
    chapter_id: str
    ordinal: int
    title: str


class DirectoryPage(StrictModel):
    schema_version: Literal[1] = Field(default=1, alias="schema")
    book_id: str
    revision: str
    checked_at: datetime
    items: list[ChapterSummary] = Field(max_length=32)
    next_cursor: str | None
    stale: bool = False


class ArtifactDescriptor(StrictModel):
    book_id: str
    chapter_id: str
    ordinal: int = 0
    title: str = ""
    content_revision: str
    artifact_version: int = 1
    artifact_sha256: str
    artifact_bytes: int
    text_bytes: int
    path: str


class JobView(StrictModel):
    job_id: str
    state: Literal["queued", "running", "succeeded", "failed", "retryable"]
    kind: str
    book_id: str | None = None
    result: list[ArtifactDescriptor] = Field(default_factory=list)
    error: dict | None = None
    created_at: datetime
    updated_at: datetime


class ErrorBody(StrictModel):
    code: str
    retryable: bool = False
    retry_after_seconds: int | None = None
    message: str = Field(max_length=256)
    request_id: str
    cached_available: bool = False


class PrepareRequest(StrictModel):
    chapter_id: str = Field(min_length=1, max_length=64)


class ImportRequest(StrictModel):
    provider_ref: str = Field(min_length=1, max_length=256)


class Progress(StrictModel):
    schema_version: Literal[1] = Field(default=1, alias="schema")
    device_id: str = Field(min_length=1, max_length=64)
    sequence: int = Field(ge=0, le=9_223_372_036_854_775_807)
    book_id: str = Field(min_length=1, max_length=64)
    chapter_id: str = Field(min_length=1, max_length=64)
    content_revision: str = Field(min_length=1, max_length=128)
    anchor_unit: Literal["unicode_scalar"] = "unicode_scalar"
    text_offset: int = Field(ge=0, le=262_144)
    chapter_fraction: float = Field(ge=0, le=1)
    layout_fingerprint: str = Field(max_length=128)
    page_hint: int | None = Field(default=None, ge=0)
    updated_at: datetime


def utc_iso() -> str:
    return now_utc().isoformat().replace("+00:00", "Z")
