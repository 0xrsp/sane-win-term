"""Generates the sane-term app icon from the pixel-art grids below (single source of truth).

Writes assets/icon.svg (32x32 grid), assets/icon-256.png and src/app/sane-term.ico (16..256 px, PNG entries).
Every size is a nearest-neighbor integer scale of the largest grid that divides it.
Run from anywhere with `python -I tools/gen_icon.py`; `--preview <dir>` also writes inspection images.
Stdlib only.
"""

import os
import struct
import sys
import zlib

# char -> RGBA
PALETTE = {
    '.': (0, 0, 0, 0),          # transparent
    'B': (0x4A, 0x90, 0xE2, 255),  # window frame / title bar
    'h': (0x7D, 0xB4, 0xF0, 255),  # title bar highlight (32 grid)
    'w': (0xE8, 0xF1, 0xFC, 255),  # title bar dots
    'D': (0x16, 0x1B, 0x24, 255),  # screen
    'W': (0xF4, 0xF7, 0xFB, 255),  # letter S
    'G': (0x5B, 0xD6, 0x8A, 255),  # prompt chevron
}

GRID_16 = [
    ".BBBBBBBBBBBBBB.",
    "BBwBwBwBBBBBBBBB",
    "BBBBBBBBBBBBBBBB",
    "BDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDB",
    "BDDDDDDDWWWWDDDB",
    "BDDGDDDWWWWWWDDB",
    "BDDDGDDWWDDDDDDB",
    "BDDDDGDWWWWWDDDB",
    "BDDDGDDDWWWWWDDB",
    "BDDGDDDDDDDWWDDB",
    "BDDDDDDWWWWWWDDB",
    "BDDDDDDDWWWWDDDB",
    "BDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDB",
    ".BBBBBBBBBBBBBB.",
]

GRID_20 = [
    ".BBBBBBBBBBBBBBBBBB.",
    "BBwBwBwBBBBBBBBBBBBB",
    "BBBBBBBBBBBBBBBBBBBB",
    "BDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDWWWWWDDDDB",
    "BDDDDDDDDWWWWWWWDDDB",
    "BDDDGDDDDWWDDDWWDDDB",
    "BDDDDGDDDWWDDDDDDDDB",
    "BDDDDDGDDWWWWWWDDDDB",
    "BDDDDGDDDDWWWWWWDDDB",
    "BDDDGDDDDDDDDDWWDDDB",
    "BDDDDDDDDWWDDDWWDDDB",
    "BDDDDDDDDWWWWWWWDDDB",
    "BDDDDDDDDDWWWWWDDDDB",
    "BDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDB",
    ".BBBBBBBBBBBBBBBBBB.",
]

GRID_24 = [
    ".BBBBBBBBBBBBBBBBBBBBBB.",
    "BBwwBwwBwwBBBBBBBBBBBBBB",
    "BBwwBwwBwwBBBBBBBBBBBBBB",
    "BBBBBBBBBBBBBBBBBBBBBBBB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDWWWWWWDDDDDB",
    "BDDDDDDDDDDWWWWWWWWDDDDB",
    "BDDDDDDDDDDWWDDDDWWDDDDB",
    "BDDDDGGDDDDWWDDDDDDDDDDB",
    "BDDDDDGGDDDWWDDDDDDDDDDB",
    "BDDDDDDGGDDWWWWWWWDDDDDB",
    "BDDDDDGGDDDDWWWWWWWDDDDB",
    "BDDDDGGDDDDDDDDDDWWDDDDB",
    "BDDDDDDDDDDDDDDDDWWDDDDB",
    "BDDDDDDDDDDWWDDDDWWDDDDB",
    "BDDDDDDDDDDWWWWWWWWDDDDB",
    "BDDDDDDDDDDDWWWWWWDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDB",
    ".BBBBBBBBBBBBBBBBBBBBBB.",
]

GRID_32 = [
    "..hhhhhhhhhhhhhhhhhhhhhhhhhhhh..",
    ".BBBBBBBBBBBBBBBBBBBBBBBBBBBBBB.",
    "BBBwwBwwBwwBBBBBBBBBBBBBBBBBBBBB",
    "BBBwwBwwBwwBBBBBBBBBBBBBBBBBBBBB",
    "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
    "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDWWWWWWWDDDDDDB",
    "BDDDDDDDDDDDDDDDDWWWWWWWWWDDDDDB",
    "BDDDDDDDDDDDDDDDWWWWWWWWWWWDDDDB",
    "BDDDDDGGGDDDDDDDWWWDDDDDWWWDDDDB",
    "BDDDDDDGGGDDDDDDWWWDDDDDDDDDDDDB",
    "BDDDDDDDGGGDDDDDWWWWDDDDDDDDDDDB",
    "BDDDDDDDDGGGDDDDWWWWWWWWWDDDDDDB",
    "BDDDDDDDDDGGGDDDDWWWWWWWWWDDDDDB",
    "BDDDDDDDDGGGDDDDDDWWWWWWWWWDDDDB",
    "BDDDDDDDGGGDDDDDDDDDDDDWWWWDDDDB",
    "BDDDDDDGGGDDDDDDDDDDDDDDWWWDDDDB",
    "BDDDDDGGGDDDDDDDWWWDDDDDWWWDDDDB",
    "BDDDDDDDDDDDDDDDWWWWWWWWWWWDDDDB",
    "BDDDDDDDDDDDDDDDDWWWWWWWWWDDDDDB",
    "BDDDDDDDDDDDDDDDDDWWWWWWWDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    "BDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDB",
    ".BDDDDDDDDDDDDDDDDDDDDDDDDDDDDB.",
    "..BBBBBBBBBBBBBBBBBBBBBBBBBBBB..",
]

GRIDS = {16: GRID_16, 20: GRID_20, 24: GRID_24, 32: GRID_32}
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
    n = max(g for g in GRIDS if size % g == 0)
    k = size // n
    return [[PALETTE[GRIDS[n][y // k][x // k]] for x in range(size)] for y in range(size)]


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
    n = max(GRIDS)
    grid = GRIDS[n]
    lines = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {n} {n}" width="{n * 8}" height="{n * 8}" '
             'shape-rendering="crispEdges">']
    for y, row in enumerate(grid):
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


def composite(img, bg, margin, zoom):
    """img over a solid background with a margin, nearest-neighbor zoomed."""
    n = len(img)
    out = []
    for y in range(n + 2 * margin):
        row = []
        for x in range(n + 2 * margin):
            px = bg
            if margin <= x < n + margin and margin <= y < n + margin:
                r, g, b, a = img[y - margin][x - margin]
                px = tuple((c * a + d * (255 - a)) // 255 for c, d in zip((r, g, b), bg))
            row.extend([px + (255,)] * zoom)
        out.extend([row] * zoom)
    return out


def write_previews(folder):
    os.makedirs(folder, exist_ok=True)
    bgs = {'dark': (0x20, 0x20, 0x20), 'light': (0xF3, 0xF3, 0xF3)}
    for name, bg in bgs.items():
        for s in (16, 20, 24, 32, 40, 48, 256):
            with open(os.path.join(folder, f'{s}-{name}.png'), 'wb') as f:
                f.write(png_bytes(composite(render(s), bg, 8, 1)))
        for s in (16, 20, 24, 32):
            with open(os.path.join(folder, f'{s}-{name}-x8.png'), 'wb') as f:
                f.write(png_bytes(composite(render(s), bg, 2, 256 // s)))
    # Contact sheet: actual sizes side by side on dark and light, zoomed x3 for viewing.
    sizes = (16, 20, 24, 32, 40, 48)
    pad = 8
    w = sum(sizes) + pad * (len(sizes) + 1)
    h = (max(sizes) + 2 * pad) * 2
    sheet = [[bgs['dark'] + (255,)] * w for _ in range(h // 2)] + [[bgs['light'] + (255,)] * w for _ in range(h // 2)]
    for band, bg in enumerate(bgs.values()):
        x0 = pad
        for s in sizes:
            img = render(s)
            y0 = band * (h // 2) + pad
            for y in range(s):
                for x in range(s):
                    r, g, b, a = img[y][x]
                    sheet[y0 + y][x0 + x] = tuple((c * a + d * (255 - a)) // 255 for c, d in zip((r, g, b), bg)) + (255,)
            x0 += s + pad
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
