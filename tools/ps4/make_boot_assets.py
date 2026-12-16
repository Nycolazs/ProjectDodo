#!/usr/bin/env python3
"""The PS4 boot screen's and quick menu's pictures, from Project Dodo's own emblem and an openly licensed font.

The PS4 port loads them from /app0/boot (runtime/src/ps4/ps4_boot_draw.cpp, boot_draw_load; ps4_menu.cpp, load_font):

  background.rgba  1920x1080, 4 bytes a pixel (R, G, B, A), rows top to bottom, no header. The emblem and the name sit
                   above the band (x 300..1620, y 600..830) where the code draws the bar and the texts over a copy of
                   this picture, so the band is left plain.
  font.bin         the boot screen's texts and the menu's title, drawn as they are: white letters with a dark outline.
  menu_font.bin    the menu's texts: plain glyphs (only their alpha counts), coloured and shadowed by the code.

Both fonts are "SMWF": the magic "SMWF", cell_w (u16 LE), cell_h (u16 LE), first (u8), count (u8), then count advances
(u8, pixels), then count cells of cell_w x cell_h RGBA, character first + k in cell k. The code draws a cell's top left
corner at the pen and moves the pen by the advance; characters outside first..first+count-1 are skipped. The texts are
C++ strings walked byte by byte (no UTF-8 decoding), so only printable ASCII (32..126) is drawn: a Latin-1 glyph would
only turn a UTF-8 "é" into two wrong letters.

The emblem is tools/make_emblem.py's dodo (its shapes, drawn here without the tile), the lettering Nunito Bold
(assets/fonts/Nunito-700.ttf, SIL Open Font License 1.1, assets/fonts/OFL-Nunito.txt). No other picture or font.
The same Pillow and FreeType give the same bytes.

usage: make_boot_assets.py --out DIR [--preview DIR]   writes the three files (and PNG previews)
       make_boot_assets.py --check DIR                 checks three files against the loaders' rules
Needs Pillow to write; --check needs only Python."""
import argparse
import os
import struct
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
FONT = os.path.join(ROOT, 'assets', 'fonts', 'Nunito-700.ttf')

# ps4_boot_draw.h / ps4_boot_draw.cpp
W, H = 1920, 1080
BAR_X0, BAR_X1, BAR_Y, BAR_H, BORDER = 345, 1575, 618, 36, 5
TEXT_Y, CREDIT_Y = 676, 760
BAND_X0, BAND_X1, BAND_Y0, BAND_Y1 = 300, 1620, 600, 830
TRACK, FILL, WHITE = (30, 44, 114), (255, 194, 31), (255, 255, 255)
# ps4_menu.cpp: rows kRowH = 52 apart, the selection from y - 4 to y + 46; the footer and the note 48 apart
MENU_PANEL, MENU_GOLD, MENU_WHITE = (16, 22, 64), (255, 194, 31), (245, 247, 255)
MENU_NAVY, MENU_GREY = (16, 20, 60), (170, 180, 215)
MENU_CELL_H = 42  # a capital's middle at the cell's middle: that of the selection, and of the frame counter's label

FIRST, LAST = 32, 126  # printable ASCII
BOOT_SIZE, BOOT_STROKE = 44, 4  # font.bin: Nunito at 44 px, a 4 px outline
MENU_SIZE = 32
OUTLINE = (9, 33, 29)  # a darker tile green: reads on the green background and on the menu's navy panel


# ---- the files' rules (the loaders', and what the layout needs) -----------------------------------------------------

def parse_font(data):
    """(cell_w, cell_h, first, count, advances, cells) as boot_draw_load and load_font read it; ValueError if they
    would refuse it."""
    if len(data) < 10 or data[:4] != b'SMWF':
        raise ValueError('no SMWF header')
    cell_w, cell_h, first, count = struct.unpack_from('<HHBB', data, 4)
    if len(data) != 10 + count + count * cell_w * cell_h * 4:
        raise ValueError(f'{len(data)} bytes, not 10 + {count} + {count} x {cell_w} x {cell_h} x 4')
    return cell_w, cell_h, first, count, data[10:10 + count], data[10 + count:]


def check_dir(folder):
    """What is wrong with the three files in `folder`, as a list of sentences (empty: nothing)."""
    errors = []

    def read(name):
        try:
            with open(os.path.join(folder, name), 'rb') as f:
                return f.read()
        except OSError as e:
            errors.append(f'{name}: {e.strerror}')
            return None

    bg = read('background.rgba')
    if bg is not None:
        if len(bg) != W * H * 4:
            errors.append(f'background.rgba: {len(bg)} bytes, not {W} x {H} x 4')
        elif bg[3::4] != b'\xff' * (W * H):
            errors.append('background.rgba: not opaque')
    # font.bin: the stage under the bar and the credit line below it stay inside the band; menu_font.bin: a row's
    # text inside its selection, and the footer above the note
    for name, max_h in (('font.bin', BAND_Y1 - CREDIT_Y), ('menu_font.bin', 48)):
        data = read(name)
        if data is None:
            continue
        try:
            cell_w, cell_h, first, count, advances, cells = parse_font(data)
        except ValueError as e:
            errors.append(f'{name}: {e}')
            continue
        if not (cell_w and cell_h and count):
            errors.append(f'{name}: empty cells ({cell_w} x {cell_h}, {count} characters)')
            continue
        if first > FIRST or first + count <= LAST:
            errors.append(f'{name}: characters {first}..{first + count - 1}, not all of {FIRST}..{LAST}')
        if cell_h > max_h:
            errors.append(f'{name}: cells {cell_h} px high, more than the layout\'s {max_h}')
        size = cell_w * cell_h * 4
        for k in range(count):
            ch = first + k
            if not advances[k] and FIRST <= ch <= LAST:
                errors.append(f'{name}: no advance for {chr(ch)!r}')
            if FIRST < ch <= LAST and not any(cells[k * size + 3:(k + 1) * size:4]):
                errors.append(f'{name}: no glyph for {chr(ch)!r}')
    return errors


# ---- drawing --------------------------------------------------------------------------------------------------------

def load_pillow():
    global Image, ImageDraw, ImageFilter, ImageFont
    try:
        from PIL import Image, ImageDraw, ImageFilter, ImageFont
    except ImportError:
        raise SystemExit('make_boot_assets: writing the assets needs Pillow 9.1 or newer (pip install pillow)')


def font(size):
    return ImageFont.truetype(FONT, size, layout_engine=ImageFont.Layout.BASIC)


def make_font(size, stroke, cell_h=None, cap_mid=None):
    """An SMWF font of characters FIRST..LAST: white letters with an OUTLINE stroke px wide, or plain (stroke 0).
    With cell_h, the baseline is put so that a capital's middle is cap_mid px from the top."""
    f = font(size)
    chars = [chr(c) for c in range(FIRST, LAST + 1)]
    boxes = [f.getbbox(c, stroke_width=stroke, anchor='ls') for c in chars]
    left = max(0, -min(b[0] for b in boxes))
    if cell_h is None:
        baseline = -min(b[1] for b in boxes)
        cell_h = baseline + max(b[3] for b in boxes)
    else:
        cap = -f.getbbox('H', anchor='ls')[1]
        baseline = round(cap_mid + cap / 2)
        if baseline + min(b[1] for b in boxes) < 0 or baseline + max(b[3] for b in boxes) > cell_h:
            raise SystemExit(f'Nunito at {size} px does not fit {cell_h} px cells')
    cell_w = left + max(b[2] for b in boxes)
    advances, cells = bytearray(), bytearray()
    for c in chars:
        # half the outline's width more between letters, so that one's outline does not cover the last one's white
        advances.append(round(f.getlength(c)) + stroke // 2)
        whole = Image.new('L', (cell_w, cell_h))
        ImageDraw.Draw(whole).text((left, baseline), c, font=f, fill=255, stroke_width=stroke, stroke_fill=255,
                                   anchor='ls')
        inner = Image.new('L', (cell_w, cell_h))
        ImageDraw.Draw(inner).text((left, baseline), c, font=f, fill=255, anchor='ls')
        cell = Image.composite(Image.new('RGB', (cell_w, cell_h), WHITE),
                               Image.new('RGB', (cell_w, cell_h), OUTLINE if stroke else WHITE), inner)
        cell.putalpha(whole)
        cells += cell.tobytes()
    return b'SMWF' + struct.pack('<HHBB', cell_w, cell_h, FIRST, len(chars)) + bytes(advances) + bytes(cells)


def dodo(height):
    """make_emblem.py's bird, without its tile, `height` px high (the tile's height: the bird fills most of it), on a
    transparent picture. Drawn 4 times larger and reduced."""
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    import make_emblem as e
    n = height * 4
    u = n / 16
    im = Image.new('RGBA', (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    for kind, color, path, width in e.SHAPES:
        p = [(x * u, y * u) for x, y in e.points(path, 48)]
        r = width * e.FIT[0] * 14 / 1024 * u / (1 if kind == 'dot' else 2)
        if kind == 'fill':
            d.polygon(p, fill=color + (255,))
            continue
        if kind == 'line':
            d.line(p, fill=color + (255,), width=round(2 * r))
        for x, y in p:
            d.ellipse((x - r, y - r, x + r, y + r), fill=color + (255,))
    return im.resize((height, height), Image.BOX), e


def shadow(layer, blur, opacity, offset):
    """A soft dark copy of `layer`'s shape, moved by `offset`."""
    a = layer.getchannel('A').point(lambda v: v * opacity // 255)
    out = Image.new('RGBA', layer.size, OUTLINE + (0,))
    out.putalpha(a)
    moved = Image.new('RGBA', layer.size, OUTLINE + (0,))
    moved.paste(out, offset)
    return moved.filter(ImageFilter.GaussianBlur(blur))


def make_background():
    """The brand green, lighter behind the emblem; the bird and the name side by side above the band."""
    bird, e = dodo(470)
    tile = e.TILE
    light = tuple(min(255, round(c * 1.55 + 6)) for c in tile)
    dark = tuple(round(c * 0.62) for c in tile)
    # a glow centred on the emblem, and darker corners
    glow = Image.radial_gradient('L').resize((2600, 1500), Image.BICUBIC)
    glow = glow.crop((1300 - W // 2, 750 - 330, 1300 + W // 2, 750 - 330 + H))
    im = Image.composite(Image.new('RGB', (W, H), tile), Image.new('RGB', (W, H), light), glow)
    corners = Image.radial_gradient('L').resize((2900, 2100), Image.BICUBIC).crop(
        (1450 - W // 2, 1050 - H // 2, 1450 + W // 2, 1050 + H // 2)).point(lambda v: max(0, v - 150) * 255 // 105)
    im = Image.composite(Image.new('RGB', (W, H), dark), im, corners).convert('RGBA')

    # the name: "Project" in cream and "Dodo" in coral on two lines, in the dark logo's colours
    # (assets/logo-dark.svg); the letters are Nunito, not the logo's own
    big = font(178)
    words = (('Project', e.CREAM), ('Dodo', e.CORAL))
    widths = [round(big.getlength(w)) for w, _ in words]
    gap, line = 36, 168
    total = bird.width + gap + max(widths)
    x0, top = (W - total) // 2, 80
    lay = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    lay.alpha_composite(bird, (x0, top))
    tx, base = x0 + bird.width + gap, top + bird.height // 2 + 6
    d = ImageDraw.Draw(lay)
    for k, (w, c) in enumerate(words):
        d.text((tx, base - line // 2 + k * line), w, font=big, fill=c + (255,), anchor='ls')
    # what shows, centred across the screen and in the 600 px above the band
    x1, y1, x2, y2 = lay.getbbox()
    dx, dy = (W - x1 - x2) // 2, (BAND_Y0 - 10 - y1 - y2) // 2
    moved = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    moved.paste(lay.crop((x1, y1, x2, y2)), (x1 + dx, y1 + dy))
    lay = moved
    # a soft shadow under the feet and under the letters
    feet = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    ImageDraw.Draw(feet).ellipse((x0 + dx + 145, top + dy + 377, x0 + dx + 317, top + dy + 401), fill=OUTLINE + (140,))
    im.alpha_composite(feet.filter(ImageFilter.GaussianBlur(10)))
    im.alpha_composite(shadow(lay, 14, 120, (0, 10)))
    im.alpha_composite(lay)
    assert lay.getbbox()[3] < BAND_Y0, 'the emblem reaches into the band'
    return im.tobytes()


def generate(out, preview=None):
    load_pillow()
    files = {'background.rgba': make_background(),
             'font.bin': make_font(BOOT_SIZE, BOOT_STROKE),
             'menu_font.bin': make_font(MENU_SIZE, 0, MENU_CELL_H, MENU_CELL_H / 2)}
    os.makedirs(out, exist_ok=True)
    for name, data in files.items():
        with open(os.path.join(out, name), 'wb') as f:
            f.write(data)
    if preview:
        write_previews(files, preview)


# ---- previews: what ps4_boot_draw.cpp and ps4_menu.cpp make of the files --------------------------------------------

class Canvas:
    """An RGBA picture with the code's blending (band_put, Canvas::put)."""

    def __init__(self, data, w, h):
        self.px, self.w, self.h = bytearray(data), w, h

    def put(self, x, y, c, a):
        if a <= 0 or not (0 <= x < self.w and 0 <= y < self.h):
            return
        i = (y * self.w + x) * 4
        p = self.px
        p[i], p[i + 1], p[i + 2], p[i + 3] = ((c[0] * a + p[i] * (255 - a)) // 255,
                                              (c[1] * a + p[i + 1] * (255 - a)) // 255,
                                              (c[2] * a + p[i + 2] * (255 - a)) // 255, 255)

    def rect(self, x0, y0, x1, y1, c, a):
        for y in range(max(0, y0), min(self.h, y1)):
            for x in range(max(0, x0), min(self.w, x1)):
                self.put(x, y, c, a)

    def pill(self, x0, x1, y, h, c):
        r = h / 2
        for py in range(y, y + h):
            for px in range(x0, x1):
                cx, cy = px + .5, py + .5 - (y + r)
                dx = x0 + r - cx if cx < x0 + r else cx - (x1 - r) if cx > x1 - r else 0
                cover = min(1.0, max(0.0, .5 - ((dx * dx + cy * cy) ** .5 - r)))
                if cover > 0:
                    self.put(px, py, c, int(cover * 255))

    def text(self, fnt, s, x, y, tint=None, alpha=255):
        cell_w, cell_h, first, count, adv, cells = fnt
        for ch in s.encode():
            if not first <= ch < first + count:
                continue
            k, base = ch - first, (ch - first) * cell_w * cell_h * 4
            for cy in range(cell_h):
                for cx in range(cell_w):
                    i = base + (cy * cell_w + cx) * 4
                    if cells[i + 3]:
                        self.put(x + cx, y + cy, tint or tuple(cells[i:i + 3]), cells[i + 3] * alpha // 255)
            x += adv[k]

    def image(self):
        return Image.frombytes('RGBA', (self.w, self.h), bytes(self.px))


def width(fnt, s):
    first, count, adv = fnt[2], fnt[3], fnt[4]
    return sum(adv[c - first] for c in s.encode() if first <= c < first + count)


def write_previews(files, folder):
    os.makedirs(folder, exist_ok=True)
    boot, menu = parse_font(files['font.bin']), parse_font(files['menu_font.bin'])
    # boot_draw: the bar at 62 %, the stage, the percentage and the credit line
    cv = Canvas(files['background.rgba'], W, H)
    cv.pill(BAR_X0 - BORDER, BAR_X1 + BORDER, BAR_Y - BORDER, BAR_H + 2 * BORDER, WHITE)
    cv.pill(BAR_X0, BAR_X1, BAR_Y, BAR_H, TRACK)
    cv.pill(BAR_X0, BAR_X0 + (BAR_X1 - BAR_X0) * 62 // 100, BAR_Y, BAR_H, FILL)
    cv.text(boot, 'Loading game files: 412 MB', BAR_X0, TEXT_Y)
    cv.text(boot, '62%', BAR_X1 - width(boot, '62%'), TEXT_Y)
    credit = 'by ShiroKlein'
    cv.text(boot, credit, (W - width(boot, credit)) // 2, CREDIT_Y)
    cv.image().convert('RGB').save(os.path.join(folder, 'boot.png'))

    # both fonts: font.bin on the background and on the menu's panel; menu_font.bin as the menu draws it
    sample = ''.join(chr(c) for c in range(FIRST, LAST + 1))
    lines = [sample[k:k + 48] for k in range(0, len(sample), 48)]
    pw, ph = 1600, 2 * len(lines) * boot[1] + 20 + 20 + 3 * len(lines) * 52 + 2 * 52 + 10
    bg = bytes(files['background.rgba'][(BAND_Y0 * W + 160) * 4:(BAND_Y0 * W + 160 + pw) * 4])
    cv = Canvas(bg * ph, pw, ph)
    cv.rect(0, len(lines) * boot[1] + 10, pw, ph, MENU_PANEL, 255)
    y = 0
    for k, ln in enumerate(lines + lines):
        if k == len(lines):
            y += 20
        cv.text(boot, ln, 24, y)
        y += boot[1]
    y += 20
    for tint in (MENU_WHITE, MENU_GREY, MENU_GOLD):
        for ln in lines[:2]:
            cv.text(menu, ln, 26, y + 2, (0, 0, 0), 150)
            cv.text(menu, ln, 24, y, tint)
            y += 52
    cv.rect(16, y - 4, pw - 16, y + 46, MENU_GOLD, 245)
    cv.text(menu, 'Resolution', 40, y, MENU_NAVY)
    v = '<  FSR Quality 1280x720  >'
    cv.text(menu, v, pw - 40 - width(menu, v), y, MENU_NAVY)
    cv.text(menu, 'Frame counter', 40, y + 52 + 2, (0, 0, 0), 150)
    cv.text(menu, 'Frame counter', 40, y + 52, MENU_WHITE)
    cv.image().convert('RGB').save(os.path.join(folder, 'fonts.png'))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', help='the folder to write background.rgba, font.bin and menu_font.bin to')
    ap.add_argument('--preview', help='also write boot.png and fonts.png there: what the console draws')
    ap.add_argument('--check', metavar='DIR', help='check the three files in DIR instead')
    a = ap.parse_args()
    if bool(a.out) == bool(a.check):
        ap.error('give --out or --check')
    if a.check:
        errors = check_dir(a.check)
        for e in errors:
            print(e, file=sys.stderr)
        return 1 if errors else 0
    generate(a.out, a.preview)
    errors = check_dir(a.out)
    for e in errors:
        print(e, file=sys.stderr)
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
