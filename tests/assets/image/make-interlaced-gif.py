#!/usr/bin/env python3
"""Writes a small interlaced GIF89a fixture (and its expected RGBA).

The LZW stream here is deliberately the simplest legal one: a clear code before
every literal, so no dictionary entry is ever referenced and the bit width never
grows. That makes the fixture's interlace order the only thing under test.
"""
import hashlib
import struct
import sys

W, H = 40, 30
PALETTE = [(0, 0, 0), (255, 255, 0), (0, 160, 255), (220, 40, 40),
           (255, 255, 255), (40, 200, 90), (120, 60, 200), (255, 140, 0)]


def index_at(x, y):
    return ((x // 5) + (y // 5) * 3) % len(PALETTE)


def interlace_rows(h):
    rows = []
    for start, step in ((0, 8), (4, 8), (2, 4), (1, 2)):
        rows.extend(range(start, h, step))
    return rows


def lzw_literals(indices, code_size):
    clear = 1 << code_size
    eoi = clear + 1
    bits = []
    for v in indices:
        bits.append(clear)
        bits.append(v)
    bits.append(eoi)
    out = bytearray()
    acc = 0
    n = 0
    width = code_size + 1
    for code in bits:
        acc |= code << n
        n += width
        while n >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            n -= 8
    if n:
        out.append(acc & 0xFF)
    return bytes(out)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    code_size = 3
    rows = interlace_rows(H)
    indices = []
    for y in rows:
        for x in range(W):
            indices.append(index_at(x, y))
    stream = lzw_literals(indices, code_size)
    gif = bytearray()
    gif += b"GIF89a"
    gif += struct.pack("<HH", W, H)
    gif += bytes([0x80 | (2 << 4) | ((len(PALETTE) - 1).bit_length() - 1), 0, 0])
    for i in range(8):
        gif += bytes(PALETTE[i])
    gif += bytes([0x2C])
    gif += struct.pack("<HHHH", 0, 0, W, H)
    gif += bytes([0x40])  # interlaced
    gif += bytes([code_size])
    at = 0
    while at < len(stream):
        n = min(255, len(stream) - at)
        gif += bytes([n]) + stream[at:at + n]
        at += n
    gif += bytes([0])
    gif += bytes([0x3B])
    with open(out + "/gif-interlaced.gif", "wb") as f:
        f.write(gif)
    expect = bytearray()
    for y in range(H):
        for x in range(W):
            r, g, b = PALETTE[index_at(x, y)]
            expect += bytes((r, g, b, 255))
    print("gif-interlaced.gif", hashlib.sha256(expect).hexdigest())


if __name__ == "__main__":
    main()
