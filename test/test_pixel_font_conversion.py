"""Pixel-grid conversion must preserve bits, padded rows and blank advances."""
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib/EpdFont/scripts'))
from fontconvert_sdcard import _pack_pixel_glyph


def slot(buffer, pitch=2, width=3, rows=2):
    return SimpleNamespace(
        bitmap=SimpleNamespace(buffer=buffer, pitch=pitch, width=width, rows=rows),
        advance=SimpleNamespace(x=4 * 64), bitmap_left=-1, bitmap_top=2)


def unpack(data, width, height):
    return [[(data[(y * width + x) // 4] >> (6 - (y * width + x) % 4 * 2)) & 3
             for x in range(width)] for y in range(height)]


class PixelFontConversionTest(unittest.TestCase):
    def test_integer_enlargement_ignores_row_padding(self):
        glyph, data = _pack_pixel_glyph(slot([0xA0, 0xFF, 0x40, 0xFF]), 17, 65, 2)
        self.assertEqual(unpack(data, 6, 4), [
            [3, 3, 0, 0, 3, 3], [3, 3, 0, 0, 3, 3],
            [0, 0, 3, 3, 0, 0], [0, 0, 3, 3, 0, 0]])
        self.assertEqual((glyph.width, glyph.height, glyph.left, glyph.top), (6, 4, -2, 4))
        self.assertEqual((glyph.advance_x, glyph.data_offset), (128, 17))

    def test_bottom_up_rows_match_top_down(self):
        normal = _pack_pixel_glyph(slot([0xA0, 0xFF, 0x40, 0xFF]), 0, 65, 1)
        flipped = _pack_pixel_glyph(slot([0x40, 0xFF, 0xA0, 0xFF], pitch=-2), 0, 65, 1)
        self.assertEqual(normal, flipped)
        self.assertEqual(unpack(normal[1], 3, 2), [[3, 0, 3], [0, 3, 0]])

    def test_space_retains_advance_without_bitmap(self):
        glyph, data = _pack_pixel_glyph(slot([], pitch=0, width=0, rows=0), 23, 32, 2)
        self.assertEqual(data, b'')
        self.assertEqual((glyph.width, glyph.height, glyph.advance_x, glyph.data_offset), (0, 0, 128, 23))


if __name__ == '__main__':
    unittest.main()
