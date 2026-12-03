"""Generates the Omok app icon: tools/server/static/omok.svg and tools/launcher/omok.ico.

Pure standard library (zlib PNG encoder + supersampled rasterizer), so the icon is
reproducible without extra packages:  python tools/launcher/make_icon.py
design() is the single source for both outputs (64x64 design grid, one variant per size band).
"""
from __future__ import annotations

import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SVG_PATH = ROOT / "tools" / "server" / "static" / "omok.svg"
ICO_PATH = Path(__file__).resolve().with_name("omok.ico")
SIZES = (16, 20, 24, 32, 40, 48, 64, 256)
SMALL_MAX = 48  # up to this size the board loses its rim, lines are 1px and the stones grow

WOOD = (0xD9, 0xA4, 0x41)
WOOD_TOP = (0xE2, 0xB2, 0x58)  # large sizes fade from this to WOOD, top to bottom
RIM = (0x8C, 0x5E, 0x2A)
GRID = (0x4A, 0x2F, 0x14)
BLACK = (0x11, 0x11, 0x11)
WHITE = (0xF8, 0xF8, 0xF4)
WHITE_EDGE = (0x2B, 0x2B, 0x2B)

TILE = (0.0, 0.0, 64.0, 64.0, 14.0)  # x, y, w, h, corner radius


def design(size: int) -> dict:
    """Geometry in the 64x64 design grid for one output size."""
    if size <= SMALL_MAX:
        px = 64.0 / size  # one output pixel
        # grid lines sit on pixel centres so a 1px line stays crisp
        lo = (round(22.0 / px - 0.5) + 0.5) * px
        hi = (round(44.0 / px - 0.5) + 0.5) * px
        return {"rim": 0.0, "line": px, "at": (lo, hi), "radius": 15.0, "edge": px,
                "tile_r": 10.0 if size >= 24 else 8.0, "fade": False}
    return {"rim": 1.5, "line": 3.0, "at": (22.0, 44.0), "radius": 13.0, "edge": 2.4,
            "tile_r": TILE[4], "fade": True}


def hexcolor(rgb: tuple[int, int, int]) -> str:
    return "#%02X%02X%02X" % rgb


def stones(d: dict):
    lo, hi = d["at"]
    return ((lo, lo, d["radius"], BLACK, BLACK, 0.0), (hi, hi, d["radius"], WHITE, WHITE_EDGE, d["edge"]))


def svg_text() -> str:
    """The UI/favicon image: the small-size design, which reads best at 24px."""
    d = design(24)
    rim = d["rim"]
    parts = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64">',
        f'<rect width="64" height="64" rx="{d["tile_r"]}" fill="{hexcolor(WOOD)}"/>',
    ]
    for at in d["at"]:
        parts.append(f'<path d="M{at:.2f} {rim}V{64 - rim}M{rim} {at:.2f}H{64 - rim}" '
                     f'stroke="{hexcolor(GRID)}" stroke-width="{d["line"]:.2f}"/>')
    for cx, cy, sr, fill, edge, ew in stones(d):
        stroke = f' stroke="{hexcolor(edge)}" stroke-width="{ew:.2f}"' if ew else ""
        parts.append(f'<circle cx="{cx:.2f}" cy="{cy:.2f}" r="{sr - ew / 2:.2f}" fill="{hexcolor(fill)}"{stroke}/>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def in_rounded_rect(px: float, py: float, radius: float, inset: float = 0.0) -> bool:
    x, y, w, h, _ = TILE
    x0, y0, x1, y1, r = x + inset, y + inset, x + w - inset, y + h - inset, max(radius - inset, 0.0)
    if not (x0 <= px <= x1 and y0 <= py <= y1):
        return False
    cx = min(max(px, x0 + r), x1 - r)
    cy = min(max(py, y0 + r), y1 - r)
    return (px - cx) ** 2 + (py - cy) ** 2 <= r * r


def mix(a: tuple, b: tuple, t: float) -> tuple:
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


def shade(px: float, py: float, d: dict):
    """Colour of the design at one point (design coordinates), or None outside the tile."""
    if not in_rounded_rect(px, py, d["tile_r"]):
        return None
    colour = RIM
    if not d["rim"] or in_rounded_rect(px, py, d["tile_r"], d["rim"]):
        colour = mix(WOOD_TOP, WOOD, py / 64.0) if d["fade"] else WOOD
        for at in d["at"]:
            if abs(px - at) <= d["line"] / 2 or abs(py - at) <= d["line"] / 2:
                colour = GRID
    for cx, cy, r, fill, edge, ew in stones(d):
        d2 = (px - cx) ** 2 + (py - cy) ** 2
        if d2 <= r * r:
            colour = edge if ew and d2 > (r - ew) ** 2 else fill
    return colour


def rasterize(size: int, samples: int = 4) -> bytes:
    scale = 64.0 / size
    d = design(size)
    rows = []
    for j in range(size):
        row = bytearray([0])  # PNG filter type 0
        for i in range(size):
            r = g = b = a = 0
            for sj in range(samples):
                for si in range(samples):
                    c = shade((i + (si + 0.5) / samples) * scale, (j + (sj + 0.5) / samples) * scale, d)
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
