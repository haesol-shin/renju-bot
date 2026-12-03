"""Generates the Omok app icon: tools/server/static/omok.svg and tools/launcher/omok.ico.

Pure standard library (zlib PNG encoder + supersampled rasterizer), so the icon is
reproducible without extra packages:  python tools/launcher/make_icon.py
The geometry below is the single source for both outputs (64x64 design grid).
"""
from __future__ import annotations

import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SVG_PATH = ROOT / "tools" / "server" / "static" / "omok.svg"
ICO_PATH = Path(__file__).resolve().with_name("omok.ico")
SIZES = (16, 24, 32, 48, 64, 256)

WOOD = (0xD9, 0xA4, 0x41)
RIM = (0x8C, 0x5E, 0x2A)
GRID = (0x4A, 0x2F, 0x14)
BLACK = (0x11, 0x11, 0x11)
WHITE = (0xF8, 0xF8, 0xF4)
WHITE_EDGE = (0x2B, 0x2B, 0x2B)

TILE = (0.0, 0.0, 64.0, 64.0, 14.0)  # x, y, w, h, corner radius
RIM_WIDTH = 3.0
LINE_AT = (22.0, 44.0)  # two grid lines per axis, running edge to edge (a board corner)
LINE_WIDTH = 3.0
STONES = (  # cx, cy, r, fill, edge, edge width
    (22.0, 22.0, 13.0, BLACK, BLACK, 0.0),
    (44.0, 44.0, 13.0, WHITE, WHITE_EDGE, 2.4),
)


def hexcolor(rgb: tuple[int, int, int]) -> str:
    return "#%02X%02X%02X" % rgb


def svg_text() -> str:
    x, y, w, h, r = TILE
    inset = RIM_WIDTH / 2
    parts = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64">',
        f'<rect x="{x + inset}" y="{y + inset}" width="{w - RIM_WIDTH}" height="{h - RIM_WIDTH}" '
        f'rx="{r - inset}" fill="{hexcolor(WOOD)}" stroke="{hexcolor(RIM)}" stroke-width="{RIM_WIDTH}"/>',
    ]
    for at in LINE_AT:
        parts.append(f'<path d="M{at} {RIM_WIDTH}V{64 - RIM_WIDTH}M{RIM_WIDTH} {at}H{64 - RIM_WIDTH}" '
                     f'stroke="{hexcolor(GRID)}" stroke-width="{LINE_WIDTH}"/>')
    for cx, cy, sr, fill, edge, ew in STONES:
        stroke = f' stroke="{hexcolor(edge)}" stroke-width="{ew}"' if ew else ""
        parts.append(f'<circle cx="{cx}" cy="{cy}" r="{sr - ew / 2}" fill="{hexcolor(fill)}"{stroke}/>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def in_rounded_rect(px: float, py: float, inset: float = 0.0) -> bool:
    x, y, w, h, r = TILE
    x0, y0, x1, y1, r = x + inset, y + inset, x + w - inset, y + h - inset, max(r - inset, 0.0)
    if not (x0 <= px <= x1 and y0 <= py <= y1):
        return False
    cx = min(max(px, x0 + r), x1 - r)
    cy = min(max(py, y0 + r), y1 - r)
    return (px - cx) ** 2 + (py - cy) ** 2 <= r * r


def shade(px: float, py: float):
    """Colour of the design at one point (design coordinates), or None outside the tile."""
    if not in_rounded_rect(px, py):
        return None
    colour = RIM if not in_rounded_rect(px, py, RIM_WIDTH) else WOOD
    if colour is WOOD:
        for at in LINE_AT:
            if abs(px - at) <= LINE_WIDTH / 2 or abs(py - at) <= LINE_WIDTH / 2:
                colour = GRID
    for cx, cy, r, fill, edge, ew in STONES:
        d2 = (px - cx) ** 2 + (py - cy) ** 2
        if d2 <= r * r:
            colour = edge if ew and d2 > (r - ew) ** 2 else fill
    return colour


def rasterize(size: int, samples: int = 4) -> bytes:
    scale = 64.0 / size
    rows = []
    for j in range(size):
        row = bytearray([0])  # PNG filter type 0
        for i in range(size):
            r = g = b = a = 0
            for sj in range(samples):
                for si in range(samples):
                    c = shade((i + (si + 0.5) / samples) * scale, (j + (sj + 0.5) / samples) * scale)
                    if c is not None:
                        r += c[0]; g += c[1]; b += c[2]; a += 1
            n = samples * samples
            if a:
                row += bytes((r // a, g // a, b // a, a * 255 // n))
            else:
                row += bytes(4)
        rows.append(bytes(row))
    return b"".join(rows)


def png(size: int) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rasterize(size), 9)) + chunk(b"IEND", b""))


def ico() -> bytes:
    images = [png(s) for s in SIZES]
    offset = 6 + 16 * len(images)
    entries = b""
    for size, data in zip(SIZES, images):
        entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    return struct.pack("<HHH", 0, 1, len(images)) + entries + b"".join(images)


if __name__ == "__main__":
    SVG_PATH.write_text(svg_text(), encoding="utf-8", newline="\n")
    ICO_PATH.write_bytes(ico())
    print(f"wrote {SVG_PATH.relative_to(ROOT)} and {ICO_PATH.relative_to(ROOT)}")
