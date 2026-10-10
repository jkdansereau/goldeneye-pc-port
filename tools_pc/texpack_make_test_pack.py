#!/usr/bin/env python3
"""Generate a minimal-encoder test texture pack (D615 verification).
Solid-colour RGBA PNGs, named <texnum>.png, into data/texpacks/test/."""
import struct, zlib, sys, os, colorsys

def png(rgba, w, h, path):
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    raw = b"".join(b"\x00" + bytes(rgba[r * w * 4:(r + 1) * w * 4]) for r in range(h))
    data = (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw))
            + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(data)

def solid(w, h, color, path):
    px = bytearray()
    for _ in range(w * h):
        px += bytes(color) + b"\xff"
    png(px, w, h, path)

d = sys.argv[1]
os.makedirs(d, exist_ok=True)
# 0..511: small red squares (probe which texnums the level actually imports)
for tn in range(512):
    solid(32, 32, (255, 0, 0), os.path.join(d, f"{tn:04d}.png"))
# a few big green ones to make any visible hit unmistakable
for tn in (0, 64, 128, 256, 384):
    solid(256, 256, (0, 255, 0), os.path.join(d, f"{tn:04d}.png"))
print(f"wrote {512 + 5} PNGs to {d}")
