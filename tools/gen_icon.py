"""Generates the sane-term app icon from the pixel-art grids below (single source of truth).

One design: a square, borderless black terminal window (14 x 12, a little wider than tall) with a gray header, three
monochrome window-control dots at the top right, and two chunky (2 px) lines of mock terminal text (a green prompt
marker + white words, then gray output). GRID_16 is the master (svg, 16/32/48/64/128/256); GRID_20 is the same drawing for
125 % DPI (20/40). Each size is a nearest-neighbor integer scale of the largest grid that divides it; 24 (150 %) is
the 20 grid centered with a transparent margin, so no size is ever resampled.
Writes assets/icon.svg, assets/icon-256.png and src/app/sane-term.ico (PNG entries).
Run from anywhere with `python -I tools/gen_icon.py`; `--preview <dir>` also writes inspection images.
Stdlib only.
"""

import os
import struct
import sys
import zlib

# char -> RGBA
PALETTE = {
    '.': (0, 0, 0, 0),             # transparent
    'H': (0x2B, 0x2B, 0x2B, 255),  # header
    'd': (0x8C, 0x8C, 0x8C, 255),  # window-control dots
    'K': (0x0D, 0x0D, 0x0D, 255),  # window body
    'W': (0xF2, 0xF2, 0xF2, 255),  # prompt text
    't': (0x8C, 0x8C, 0x8C, 255),  # output text
    'C': (0x4E, 0xC9, 0x7A, 255),  # prompt marker
}

# 14 x 12 window: 3-row header with 1 px dots, two chunky (2 px) text lines.
GRID_16 = [
    "................",
    "................",
    ".HHHHHHHHHHHHHH.",
    ".HHHHHHHHdHdHdH.",
    ".HHHHHHHHHHHHHH.",
    ".KKKKKKKKKKKKKK.",
    ".KKKKKKKKKKKKKK.",
    ".KCCKWWWWKWWWKK.",
    ".KCCKWWWWKWWWKK.",
    ".KKKKKKKKKKKKKK.",
    ".KttttKttttKttK.",
    ".KttttKttttKttK.",
    ".KKKKKKKKKKKKKK.",
    ".KKKKKKKKKKKKKK.",
    "................",
    "................",
]

# The same drawing for 20 / 40 px: 16 x 14 window, same header, dots, line height and gaps.
GRID_20 = [
    "....................",
    "....................",
    "....................",
    "..HHHHHHHHHHHHHHHH..",
    "..HHHHHHHHHHdHdHdH..",
    "..HHHHHHHHHHHHHHHH..",
    "..KKKKKKKKKKKKKKKK..",
    "..KKKKKKKKKKKKKKKK..",
    "..KKKKKKKKKKKKKKKK..",
    "..KCCKWWWWWKWWWWKK..",
    "..KCCKWWWWWKWWWWKK..",
    "..KKKKKKKKKKKKKKKK..",
    "..KtttttKttttKtttK..",
    "..KtttttKttttKtttK..",
    "..KKKKKKKKKKKKKKKK..",
    "..KKKKKKKKKKKKKKKK..",
    "..KKKKKKKKKKKKKKKK..",
    "....................",
    "....................",
    "....................",
]

GRIDS = {16: GRID_16, 20: GRID_20}
# Small / big icon sizes at 100, 125, 150, 200 % DPI (16/32, 20/40, 24/48, 32/64), plus Explorer's large views.
ICO_SIZES = (16, 20, 24, 32, 40, 48, 64, 128, 256)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def check_grids():
    for n, grid in GRIDS.items():
        assert len(grid) == n, f'grid {n}: {len(grid)} rows'
        for y, row in enumerate(grid):
            assert len(row) == n, f'grid {n} row {y}: {len(row)} columns'
            for c in row:
                assert c in PALETTE, f'grid {n} row {y}: unknown color {c!r}'


def render(size):
    """size x size image as a list of rows of RGBA tuples."""
    fits = [g for g in GRIDS if size % g == 0]
    n = max(fits) if fits else max(g for g in GRIDS if g <= size)
    k = size // n
    m = (size - n * k) // 2  # transparent margin when no grid divides the size
    clear = PALETTE['.']
    return [[PALETTE[GRIDS[n][(y - m) // k][(x - m) // k]] if m <= x < m + n * k and m <= y < m + n * k else clear
             for x in range(size)] for y in range(size)]


def png_bytes(img):
    h, w = len(img), len(img[0])
    raw = b''.join(b'\0' + bytes(c for px in row for c in px) for row in img)

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))

    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def ico_bytes(sizes):
    pngs = [png_bytes(render(s)) for s in sizes]
    out = struct.pack('<HHH', 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    for s, data in zip(sizes, pngs):
        out += struct.pack('<BBBBHHII', s % 256, s % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    return out + b''.join(pngs)


def svg_text():
    """The master grid as horizontal runs of one color."""
    n = 16
    lines = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {n} {n}" width="{n * 16}" height="{n * 16}" '
             'shape-rendering="crispEdges">']
    for y, row in enumerate(GRIDS[n]):
        x = 0
        while x < n:
            c = row[x]
            run = 1
            while x + run < n and row[x + run] == c:
                run += 1
            if PALETTE[c][3]:
                r, g, b, _ = PALETTE[c]
                lines.append(f'  <rect x="{x}" y="{y}" width="{run}" height="1" fill="#{r:02X}{g:02X}{b:02X}"/>')
            x += run
    lines.append('</svg>')
    return '\n'.join(lines) + '\n'


def write(rel, data):
    path = os.path.join(ROOT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    print(f'wrote {rel} ({len(data)} bytes)')


def over(px, bg):
    r, g, b, a = px
    return tuple((c * a + d * (255 - a)) // 255 for c, d in zip((r, g, b), bg)) + (255,)


def composite(img, bg, margin, zoom):
    """img over a solid background with a margin, nearest-neighbor zoomed."""
    n = len(img)
    out = []
    for y in range(n + 2 * margin):
        row = []
        for x in range(n + 2 * margin):
            inside = margin <= x < n + margin and margin <= y < n + margin
            px = over(img[y - margin][x - margin], bg) if inside else bg + (255,)
            row.extend([px] * zoom)
        out.extend([row] * zoom)
    return out


def write_previews(folder):
    os.makedirs(folder, exist_ok=True)
    bgs = {'dark': (0x20, 0x20, 0x20), 'light': (0xF3, 0xF3, 0xF3)}
    for name, bg in bgs.items():
        for s in (16, 20, 24, 32, 40, 48, 256):
            with open(os.path.join(folder, f'{s}-{name}.png'), 'wb') as f:
                f.write(png_bytes(composite(render(s), bg, 8, 1)))
        for s in GRIDS:
            with open(os.path.join(folder, f'{s}-{name}-x8.png'), 'wb') as f:
                f.write(png_bytes(composite(render(s), bg, 2, 8)))
    # Contact sheet: actual sizes side by side on dark and light, zoomed x3 for viewing.
    sizes = (16, 20, 24, 32, 40, 48)
    pad = 8
    w = sum(sizes) + pad * (len(sizes) + 1)
    band_h = max(sizes) + 2 * pad
    sheet = []
    for bg in bgs.values():
        band = [[bg + (255,)] * w for _ in range(band_h)]
        x0 = pad
        for s in sizes:
            img = render(s)
            for y in range(s):
                for x in range(s):
                    band[pad + y][x0 + x] = over(img[y][x], bg)
            x0 += s + pad
        sheet.extend(band)
    zoom = 3
    big = []
    for row in sheet:
        zr = [px for px in row for _ in range(zoom)]
        big.extend([zr] * zoom)
    with open(os.path.join(folder, 'sheet-x3.png'), 'wb') as f:
        f.write(png_bytes(big))
    print(f'previews in {folder}')


def main():
    check_grids()
    write('assets/icon.svg', svg_text().encode('ascii'))
    write('assets/icon-256.png', png_bytes(render(256)))
    write('src/app/sane-term.ico', ico_bytes(ICO_SIZES))
    if len(sys.argv) == 3 and sys.argv[1] == '--preview':
        write_previews(sys.argv[2])


if __name__ == '__main__':
    main()
