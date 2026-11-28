"""Deterministic, deliberately small EPUB3 chapter artifact writer."""
from hashlib import sha256
import html
import io
import re
import unicodedata
import zipfile

TEXT_LIMIT = 256 * 1024
ARTIFACT_LIMIT = 512 * 1024
UNCOMPRESSED_LIMIT = 768 * 1024
PACKAGER_VERSION = 1


def normalize_text(text: str) -> str:
    if any(not (c in "\t\r\n" or 0x20 <= ord(c) <= 0xD7FF or 0xE000 <= ord(c) <= 0xFFFD or 0x10000 <= ord(c) <= 0x10FFFF) for c in text):
        raise ValueError("chapter contains invalid XML characters")
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    text = unicodedata.normalize("NFC", text)
    if any(not (c in "\t\n\r" or 0x20 <= ord(c) <= 0xD7FF or 0xE000 <= ord(c) <= 0xFFFD or 0x10000 <= ord(c) <= 0x10FFFF) for c in text):
        raise ValueError("chapter contains characters forbidden by XML 1.0")
    paragraphs = [re.sub(r"[\t \f\v]+", " ", p).strip() for p in re.split(r"\n\s*\n", text)]
    return "\n\n".join(p for p in paragraphs if p)


def anchor_stream(text: str) -> str:
    """Text counted by the reader: paragraph characters, excluding separators."""
    return "".join(normalize_text(text).split("\n\n"))


def anchor_offset_for_paragraph(text: str, paragraph_index: int, scalar_offset: int = 0) -> int:
    paragraphs = normalize_text(text).split("\n\n")
    if paragraph_index < 0 or paragraph_index >= len(paragraphs):
        raise IndexError("paragraph index outside canonical text")
    if scalar_offset < 0 or scalar_offset > len(paragraphs[paragraph_index]):
        raise IndexError("paragraph offset outside canonical text")
    return sum(map(len, paragraphs[:paragraph_index])) + scalar_offset


def canonical_revision(title: str, text: str) -> tuple[str, str, int]:
    normalized = normalize_text(text)
    title = unicodedata.normalize("NFC", title).strip()
    if len(title.encode("utf-8")) > 256 or any(ord(c) < 0x20 for c in title):
        raise ValueError("chapter title is invalid or too long")
    normalize_text(title)
    encoded = normalized.encode("utf-8")
    if not encoded or len(encoded) > TEXT_LIMIT:
        raise ValueError("chapter text must contain 1..262144 UTF-8 bytes")
    material = b"serial-text-v1\0" + title.encode("utf-8") + b"\0" + encoded
    return sha256(material).hexdigest(), normalized, len(encoded)


def _safe_id(value: str) -> str:
    if not re.fullmatch(r"[A-Za-z0-9._:-]{1,64}", value):
        raise ValueError("identifier contains unsupported characters")
    return value


def package_chapter(book_id: str, chapter_id: str, book_title: str, title: str, text: str) -> tuple[bytes, str, str, int]:
    _safe_id(book_id)
    _safe_id(chapter_id)
    normalize_text(book_title)
    content_revision, normalized, text_bytes = canonical_revision(title, text)
    uid = html.escape(chapter_id, quote=True)
    book_name = html.escape(book_title, quote=True)
    chapter_name = html.escape(title, quote=True)
    body = "".join(f"<p>{html.escape(p, quote=False)}</p>" for p in normalized.split("\n\n"))
    entries = [
        ("mimetype", b"application/epub+zip"),
        ("META-INF/container.xml", b'<?xml version="1.0" encoding="UTF-8"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'),
        ("OEBPS/content.opf", f'<?xml version="1.0" encoding="UTF-8"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="bookid"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="bookid">{uid}</dc:identifier><dc:title>{chapter_name}</dc:title><dc:description>{book_name}</dc:description><meta property="dcterms:modified">2000-01-01T00:00:00Z</meta></metadata><manifest><item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/><item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="chapter"/></spine></package>'.encode()),
        ("OEBPS/nav.xhtml", f'<?xml version="1.0" encoding="UTF-8"?><html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><head><title>{chapter_name}</title></head><body><nav epub:type="toc"><ol><li><a href="chapter.xhtml">{chapter_name}</a></li></ol></nav></body></html>'.encode()),
        ("OEBPS/chapter.xhtml", f'<?xml version="1.0" encoding="UTF-8"?><html xmlns="http://www.w3.org/1999/xhtml"><head><title>{chapter_name}</title></head><body>{body}</body></html>'.encode()),
    ]
    if sum(len(data) for _, data in entries) > UNCOMPRESSED_LIMIT:
        raise ValueError("chapter artifact exceeds uncompressed size limit")
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_STORED) as archive:
        for name, data in entries:
            info = zipfile.ZipInfo(name, date_time=(2000, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_STORED
            info.create_system = 0
            info.external_attr = 0
            archive.writestr(info, data)
    artifact = stream.getvalue()
    if len(artifact) > ARTIFACT_LIMIT:
        raise ValueError("chapter artifact exceeds 512 KiB")
    with zipfile.ZipFile(io.BytesIO(artifact), "r") as archive:
        infos = archive.infolist()
        if not infos or infos[0].filename != "mimetype" or infos[0].compress_type != zipfile.ZIP_STORED or len(infos) > 8:
            raise ValueError("generated EPUB structure is invalid")
        if sum(info.file_size for info in infos) > UNCOMPRESSED_LIMIT or archive.testzip() is not None:
            raise ValueError("generated EPUB failed structural validation")
    return artifact, content_revision, sha256(artifact).hexdigest(), text_bytes
