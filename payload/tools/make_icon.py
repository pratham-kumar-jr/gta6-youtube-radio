#!/usr/bin/env python3
"""Draws assets/icon0.png (512x512), the home-screen tile: a red disc with a white play triangle and radio waves on
a dark background. Standard library only: python3 tools/make_icon.py"""
import math
import os
import struct
import zlib

N = 512
BG, RED, WHITE = (17, 17, 17), (230, 33, 41), (255, 255, 255)


def inside_triangle(x, y, a, b, c):
    def s(p, q, r):
        return (p[0] - r[0]) * (q[1] - r[1]) - (q[0] - r[0]) * (p[1] - r[1])
    d1, d2, d3 = s((x, y), a, b), s((x, y), b, c), s((x, y), c, a)
    return not ((d1 < 0 or d2 < 0 or d3 < 0) and (d1 > 0 or d2 > 0 or d3 > 0))


def color(x, y):
    cx, cy = N / 2, N / 2 + 10
    r = math.hypot(x - cx, y - cy)
    ang = math.degrees(math.atan2(y - cy, x - cx))      # 0 = right, -90 = up
    # two radio-wave arcs above the disc
    for rad in (190, 230):
        if abs(r - rad) < 11 and -140 < ang < -40:
            return WHITE
    if r <= 150:
        tri = ((cx - 45, cy - 70), (cx - 45, cy + 70), (cx + 75, cy))
        return WHITE if inside_triangle(x, y, *tri) else RED
    return BG


def sample(x, y):                                   # 2x2 supersampling for smooth edges
    acc = [0, 0, 0]
    for dx in (0.25, 0.75):
        for dy in (0.25, 0.75):
            c = color(x + dx, y + dy)
            for i in range(3):
                acc[i] += c[i]
    return bytes(v // 4 for v in acc)


def png(path):
    raw = b"".join(b"\x00" + b"".join(sample(x, y) for x in range(N)) for y in range(N))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    data = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", N, N, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "icon0.png")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    png(out)
    print("wrote", os.path.normpath(out))
