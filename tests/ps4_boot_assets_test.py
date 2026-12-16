#!/usr/bin/env python3
"""tools/ps4/make_boot_assets.py: its three files against the PS4 loaders' rules (ps4_boot_draw.cpp boot_draw_load,
ps4_menu.cpp load_font), the same bytes every time, and --check refusing what the loaders refuse.

usage: python3 -I tests/ps4_boot_assets_test.py   (the writing tests are skipped without Pillow)"""
import importlib.util
import os
import struct
import tempfile
import unittest

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
spec = importlib.util.spec_from_file_location('make_boot_assets',
                                              os.path.join(ROOT, 'tools', 'ps4', 'make_boot_assets.py'))
mba = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mba)
try:
    import PIL  # noqa: F401
    HAVE_PIL = True
except ImportError:
    HAVE_PIL = False


def read(folder, name):
    with open(os.path.join(folder, name), 'rb') as f:
        return f.read()


@unittest.skipUnless(HAVE_PIL, 'needs Pillow')
class Written(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.a, cls.b = os.path.join(cls.tmp.name, 'a'), os.path.join(cls.tmp.name, 'b')
        mba.generate(cls.a)
        mba.generate(cls.b)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_check_passes(self):
        self.assertEqual(mba.check_dir(self.a), [])

    def test_same_bytes(self):
        for name in ('background.rgba', 'font.bin', 'menu_font.bin'):
            self.assertEqual(read(self.a, name), read(self.b, name), name)

    def test_background(self):
        self.assertEqual(len(read(self.a, 'background.rgba')), 1920 * 1080 * 4)

    def test_fonts(self):
        for name in ('font.bin', 'menu_font.bin'):
            d = read(self.a, name)
            magic, cell_w, cell_h, first, count = struct.unpack_from('<4sHHBB', d)
            self.assertEqual((magic, first, count), (b'SMWF', 32, 95), name)
            self.assertEqual(len(d), 10 + count + count * cell_w * cell_h * 4, name)
            self.assertTrue(all(0 < a <= 255 for a in d[10:10 + count]), name)
        self.assertEqual(struct.unpack_from('<H', read(self.a, 'menu_font.bin'), 6)[0], mba.MENU_CELL_H)
        self.assertLessEqual(struct.unpack_from('<H', read(self.a, 'font.bin'), 6)[0], 830 - 760)

    def test_menu_font_is_plain(self):
        # the code colours it: every pixel white, only alpha differs
        d = read(self.a, 'menu_font.bin')
        cells = d[10 + d[9]:]
        self.assertEqual(set(cells[0::4]) | set(cells[1::4]) | set(cells[2::4]), {255})

    def test_font_is_outlined(self):
        d = read(self.a, 'font.bin')
        cell_w, cell_h = struct.unpack_from('<HH', d, 4)
        size = cell_w * cell_h * 4
        cell = d[10 + d[9] + (ord('O') - 32) * size:][:size]
        colours = {tuple(cell[i:i + 3]) for i in range(0, size, 4) if cell[i + 3] == 255}
        self.assertIn(mba.WHITE, colours)
        self.assertIn(mba.OUTLINE, colours)


class Check(unittest.TestCase):
    """--check refuses what boot_draw_load and load_font refuse."""

    def write(self, folder, bg, font, menu):
        for name, data in (('background.rgba', bg), ('font.bin', font), ('menu_font.bin', menu)):
            with open(os.path.join(folder, name), 'wb') as f:
                f.write(data)

    def font(self, cell_w=4, cell_h=6, first=32, count=95):
        cell = bytes([255, 255, 255, 0] * (cell_w * cell_h - 1) + [255, 255, 255, 255])
        return b'SMWF' + struct.pack('<HHBB', cell_w, cell_h, first, count) + bytes([5] * count) + cell * count

    def test_rules(self):
        bg = b'\x10\x20\x30\xff' * (1920 * 1080)
        with tempfile.TemporaryDirectory() as d:
            self.write(d, bg, self.font(), self.font())
            self.assertEqual(mba.check_dir(d), [])
            for bad_bg, bad_font in ((bg[:-4], self.font()), (bg, b'SMWG' + self.font()[4:]),
                                     (bg, self.font()[:-1]), (bg, self.font() + b'\0'),
                                     (bg, self.font(first=33, count=94)), (bg, self.font(cell_h=71)),
                                     (bg, self.font()[:9])):
                self.write(d, bad_bg, bad_font, self.font())
                self.assertTrue(mba.check_dir(d))
            self.write(d, bg, self.font(), self.font())
            os.remove(os.path.join(d, 'menu_font.bin'))
            self.assertTrue(mba.check_dir(d))


if __name__ == '__main__':
    unittest.main()
