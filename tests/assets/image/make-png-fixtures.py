#!/usr/bin/env python3
"""Writes the PNG fixtures the image cases decode.

Each file exercises one corner of the format: the five filter types cycling
across rows, Adam7 interlacing, every colour type at every bit depth the
specification allows, palette images with and without a tRNS alpha table, and
16-bit samples. The expected RGBA is written to manifest.txt next to the files,
one `file sha256-of-rgba` line per fixture, so a case can pin the decode without
carrying the pixels in source.

    make-png-fixtures.py <outdir>
"""
import hashlib
import os
import struct
import sys
import zlib

PNG_SIG = b"\x89PNG\r\n\x1a\n"


def chunk(t, data):
    return (struct.pack(">I", len(data)) + t + data +
            struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF))


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def filt(row, prev, kind, bpp):
    out = bytearray()
    for i, x in enumerate(row):
        a = row[i - bpp] if i >= bpp else 0
        b = prev[i] if prev else 0
        c = prev[i - bpp] if (prev and i >= bpp) else 0
        if kind == 0:
            out.append(x)
        elif kind == 1:
            out.append((x - a) & 0xFF)
        elif kind == 2:
            out.append((x - b) & 0xFF)
        elif kind == 3:
            out.append((x - ((a + b) >> 1)) & 0xFF)
        else:
            out.append((x - paeth(a, b, c)) & 0xFF)
    return bytes(out)


def pack_row(samples, depth):
    if depth == 8:
        return bytes(samples)
    if depth == 16:
        out = bytearray()
        for s in samples:
            out += struct.pack(">H", s)
        return bytes(out)
    out = bytearray()
    per = 8 // depth
    acc = 0
    n = 0
    for s in samples:
        acc = (acc << depth) | (s & ((1 << depth) - 1))
        n += 1
        if n == per:
            out.append(acc)
            acc = 0
            n = 0
    if n:
        acc <<= depth * (per - n)
        out.append(acc)
    return bytes(out)


ADAM7 = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
         (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]


def write_png(path, w, h, depth, ctype, rows, palette=None, trns=None,
              interlace=0, filters=(0,)):
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    body = b""
    passes = ADAM7 if interlace else [(0, 0, 1, 1)]
    fi = 0
    for (x0, y0, dx, dy) in passes:
        prev = None
        py = y0
        while py < h:
            samples = []
            px = x0
            while px < w:
                samples.extend(rows[py][px])
                px += dx
            row = pack_row(samples, depth)
            kind = filters[fi % len(filters)]
            fi += 1
            bpp = max(1, (channels * depth) // 8)
            body += bytes([kind]) + filt(row, prev, kind, bpp)
            prev = row
            py += dy
    data = zlib.compress(body, 9)
    ihdr = struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, interlace)
    out = PNG_SIG + chunk(b"IHDR", ihdr)
    if palette:
        out += chunk(b"PLTE", b"".join(bytes(c) for c in palette))
    if trns:
        out += chunk(b"tRNS", trns)
    out += chunk(b"IDAT", data) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(out)


def expand(v, depth):
    return {1: v * 255, 2: v * 85, 4: v * 17, 8: v, 16: v >> 8}[depth]


def rgba_of(w, h, depth, ctype, rows, palette, trns_samples):
    out = bytearray()
    for y in range(h):
        for x in range(w):
            s = rows[y][x]
            if ctype == 0:
                g = expand(s[0], depth)
                a = 0 if (trns_samples is not None and s[0] == trns_samples[0]) else 255
                out += bytes((g, g, g, a))
            elif ctype == 2:
                a = 0 if (trns_samples is not None and tuple(s[:3]) == tuple(trns_samples)) else 255
                out += bytes((expand(s[0], depth), expand(s[1], depth), expand(s[2], depth), a))
            elif ctype == 3:
                p = palette[s[0]]
                a = trns_samples[s[0]] if (trns_samples and s[0] < len(trns_samples)) else 255
                out += bytes((p[0], p[1], p[2], a))
            elif ctype == 4:
                g = expand(s[0], depth)
                out += bytes((g, g, g, expand(s[1], depth)))
            else:
                out += bytes((expand(s[0], depth), expand(s[1], depth),
                              expand(s[2], depth), expand(s[3], depth)))
    return bytes(out)


def main():
    outdir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(outdir, exist_ok=True)
    w, h = 7, 5
    manifest = []

    def emit(name, depth, ctype, rows, palette=None, trns=None, interlace=0,
             filters=(0,), trns_samples=None):
        write_png(os.path.join(outdir, name), w, h, depth, ctype, rows, palette,
                  trns, interlace, filters)
        expect = rgba_of(w, h, depth, ctype, rows, palette, trns_samples)
        manifest.append((name, hashlib.sha256(expect).hexdigest()))

    rows = [[(((x * 31) & 0xFF), ((y * 47) & 0xFF), ((x * y * 13) & 0xFF),
              (255 - x * 17 - y * 11) & 0xFF) for x in range(w)] for y in range(h)]
    emit("rgba8-filtercycle.png", 8, 6, rows, filters=(0, 1, 2, 3, 4))
    emit("rgba8-interlaced.png", 8, 6, rows, interlace=1, filters=(1, 2, 3, 4))

    rows = [[(((x * 40) & 0xFF), ((y * 60) & 0xFF), 128) for x in range(w)]
            for y in range(h)]
    emit("rgb8.png", 8, 2, rows, filters=(2,))

    for depth in (1, 2, 4):
        mx = (1 << depth) - 1
        rows = [[(((x + y) % (mx + 1)),) for x in range(w)] for y in range(h)]
        emit("grey%d.png" % depth, depth, 0, rows, filters=(0, 4))
    rows = [[(((x * 9000 + y * 3000) & 0xFFFF),) for x in range(w)] for y in range(h)]
    emit("grey16.png", 16, 0, rows, filters=(1,))

    rows = [[((x * 30) & 0xFF, (255 - y * 40) & 0xFF) for x in range(w)]
            for y in range(h)]
    emit("grey-alpha8.png", 8, 4, rows, filters=(3,))
    rows = [[((x * 7000) & 0xFFFF, (y * 12000) & 0xFFFF) for x in range(w)]
            for y in range(h)]
    emit("grey-alpha16.png", 16, 4, rows)

    rows = [[((x * 5000) & 0xFFFF, (y * 9000) & 0xFFFF, ((x + y) * 4000) & 0xFFFF,
              ((x * y) * 6000) & 0xFFFF) for x in range(w)] for y in range(h)]
    emit("rgba16.png", 16, 6, rows, filters=(4,))
    rows = [[((x * 5000) & 0xFFFF, (y * 9000) & 0xFFFF, 0x4321) for x in range(w)]
            for y in range(h)]
    emit("rgb16.png", 16, 2, rows)

    palette = [((i * 17) & 0xFF, (i * 5) & 0xFF, (255 - i * 9) & 0xFF) for i in range(16)]
    rows = [[(((x * 3 + y) % 16),) for x in range(w)] for y in range(h)]
    emit("palette4.png", 4, 3, rows, palette=palette, filters=(0, 1))
    trns = bytes([0, 64, 128, 255])
    emit("palette4-trns.png", 4, 3, rows, palette=palette, trns=trns,
         trns_samples=list(trns))

    rows = [[((x + y) & 1,) for x in range(w)] for y in range(h)]
    emit("palette1.png", 1, 3, rows, palette=[(255, 0, 0), (0, 0, 255)])
    rows = [[((x + y) & 3,) for x in range(w)] for y in range(h)]
    emit("palette2.png", 2, 3, rows,
         palette=[(0, 0, 0), (85, 85, 85), (170, 170, 170), (255, 255, 255)])

    rows = [[((x * 10) & 0xFF,) for x in range(w)] for y in range(h)]
    emit("grey8-trns.png", 8, 0, rows, trns=struct.pack(">H", 20), trns_samples=(20,))
    rows = [[((x * 10) & 0xFF, (y * 20) & 0xFF, 7) for x in range(w)] for y in range(h)]
    emit("rgb8-trns.png", 8, 2, rows, trns=struct.pack(">HHH", 10, 0, 7),
         trns_samples=(10, 0, 7))

    with open(os.path.join(outdir, "manifest.txt"), "w") as f:
        for name, digest in manifest:
            f.write("%s %s\n" % (name, digest))
    print("wrote %d PNG fixtures" % len(manifest))


if __name__ == "__main__":
    main()
