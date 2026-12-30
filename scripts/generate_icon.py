#!/usr/bin/env python3
"""Generate a clean multi-size Windows .ico icon for Sluga DAW without external dependencies."""
import math
import os
import struct
import zlib


def make_png(width: int, height: int, rgba: bytes) -> bytes:
    def chunk(chunk_type: bytes, data: bytes) -> bytes:
        c = chunk_type + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        raw.extend(rgba[y * stride : (y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
        + chunk(b"IEND", b"")
    )


def render_sluga_icon(size: int) -> bytes:
    buf = bytearray(size * size * 4)
    cx = (size - 1) * 0.5
    cy = (size - 1) * 0.5
    radius = size * 0.44
    corner = size * 0.20

    for y in range(size):
        for x in range(size):
            nx = (x - cx) / (size * 0.5)
            ny = (y - cy) / (size * 0.5)

            # Rounded square signed distance
            bx = abs(x - cx) - (size * 0.46 - corner)
            by = abs(y - cy) - (size * 0.46 - corner)
            dist = math.hypot(max(bx, 0.0), max(by, 0.0)) + min(max(bx, by), 0.0) - corner

            if dist > 1.0:
                continue

            alpha = max(0.0, min(1.0, 0.5 - dist))

            # Dark studio charcoal gradient background
            bg_r = 24 + int(16 * (1.0 - (y / max(1, size - 1))))
            bg_g = 27 + int(18 * (1.0 - (y / max(1, size - 1))))
            bg_b = 34 + int(22 * (1.0 - (y / max(1, size - 1))))

            r, g, b = float(bg_r), float(bg_g), float(bg_b)

            # Subtle metallic border ring
            if -2.2 < dist <= 0.5:
                r, g, b = 78.0, 86.0, 102.0

            # Stylized waveform / S-bar emblem (Ableton bars + Studio Pro amber/cyan accent)
            bar_count = 5
            bar_w = size * 0.095
            gap = size * 0.045
            total_w = bar_count * bar_w + (bar_count - 1) * gap
            start_x = cx - total_w * 0.5
            heights = [0.34, 0.62, 0.78, 0.52, 0.30]

            for i in range(bar_count):
                bx0 = start_x + i * (bar_w + gap)
                bx1 = bx0 + bar_w
                bh = size * heights[i] * 0.5
                if bx0 <= x <= bx1 and abs(y - cy) <= bh:
                    # Amber-to-teal studio gradient across the bars
                    t = i / (bar_count - 1)
                    # Warm Fender/Ableton Amber (#F59E0B) -> Studio Cyan (#38BDF8)
                    r = 245.0 * (1.0 - t) + 56.0 * t
                    g = 158.0 * (1.0 - t) + 189.0 * t
                    b = 11.0 * (1.0 - t) + 248.0 * t
                    # Top sheen
                    sheen = max(0.0, 1.0 - abs((y - (cy - bh * 0.5)) / max(1.0, bh)))
                    r = min(255.0, r + sheen * 25.0)
                    g = min(255.0, g + sheen * 25.0)
                    b = min(255.0, b + sheen * 25.0)
                    break

            idx = (y * size + x) * 4
            buf[idx] = int(max(0, min(255, r)))
            buf[idx + 1] = int(max(0, min(255, g)))
            buf[idx + 2] = int(max(0, min(255, b)))
            buf[idx + 3] = int(max(0, min(255, alpha * 255)))

    return bytes(buf)


def build_ico(out_path: str, sizes=(16, 32, 48, 64, 128, 256)) -> None:
    pngs = []
    for sz in sizes:
        rgba = render_sluga_icon(sz)
        pngs.append((sz, make_png(sz, sz, rgba)))

    header = struct.pack("<HHH", 0, 1, len(pngs))
    offset = 6 + 16 * len(pngs)
    entries = bytearray()
    payload = bytearray()

    for sz, png in pngs:
        w_byte = 0 if sz >= 256 else sz
        h_byte = 0 if sz >= 256 else sz
        entries.extend(struct.pack("<BBBBHHII", w_byte, h_byte, 0, 0, 1, 32, len(png), offset))
        payload.extend(png)
        offset += len(png)

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(entries)
        f.write(payload)


if __name__ == "__main__":
    script_dir = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.dirname(script_dir)
    ico_path = os.path.join(repo_root, "resources", "win", "sluga.ico")
    build_ico(ico_path)
    print(f"Generated {ico_path}")
