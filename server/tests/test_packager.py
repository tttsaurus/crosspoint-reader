from zipfile import ZipFile
from io import BytesIO

from serial_server.packager import anchor_offset_for_paragraph, anchor_stream, package_chapter


def test_packager_is_deterministic_valid_and_escaped():
    args = ("fixture:demo", "1", "Book <name>", "章 <一>", "甲🙂\n\n乙 & <丙>")
    first = package_chapter(*args)
    second = package_chapter(*args)
    assert first == second
    with ZipFile(BytesIO(first[0])) as epub:
        assert epub.namelist()[0] == "mimetype"
        assert epub.read("mimetype") == b"application/epub+zip"
        body = epub.read("OEBPS/chapter.xhtml").decode()
        assert "<h1>" not in body
        assert "&lt;丙&gt;" in body


def test_anchor_stream_excludes_paragraph_boundary_and_counts_scalars():
    text = "甲🙂\n\n乙"
    assert anchor_stream(text) == "甲🙂乙"
    assert len(anchor_stream(text)) == 3
    assert anchor_offset_for_paragraph(text, 1) == 2
    assert anchor_offset_for_paragraph(text, 1, 1) == 3
