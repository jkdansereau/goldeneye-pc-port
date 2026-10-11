#!/usr/bin/env python3
"""B2 companion (ROADMAP #100, docs/dev/TEXPACK-PLAN.md): model-seg G_NOOP
texnum census.

The bg room DLs reference textures by number in G_NOOP words (see
`level_census.py`), and the model display lists do the same: e.g.
`GproximitymineZ` carries G_NOOP texnums 944/945 and `PlandmineZ` 2469/2470,
matching the pack's `Objects/Weapons/Mines` joined texnums 940-942. Model
texnums are what the pack's `Areas`/`Objects/Weapons` model-texture PNGs
join onto, and a level's model set is not statically level-scoped (a model
segs into every level that instantiates it), so this census is GLOBAL:
model seg -> texnum set. `level_census.py` (bg) + this (models) + the B0
`texnumd` dumps (sprite banks) are the three candidate pools B3 scores
against.

Walks every model file in the ROM file table (`CGP*` names, `is_model_name`
in `d43_emit.py`): raw-deflate behind the 2-byte 0x1172 header, and scans
the whole blob for G_NOOP words (w0 >> 24 == 0xC0) collecting w1 & 0xFFF
(low) and (w1 >> 12) & 0xFFF (high, TEXTURETYPE_DETAIL, tex.c:919) when
non-zero. The scan is position-agnostic: model segs interleave GDLs with
texture data, and spurious hits inside texture bytes are filtered
downstream by cross-checking against the image list (`texheader` rows).

Usage: python tools_pc/texpack/model_census.py [out.csv] [region]
"""
import csv
import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
import d43_emit  # noqa: E402  (sets sys.argv = ["", region] before import)
import texheader  # noqa: E402


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "scratch", "model_texnum_census.csv")
    region = sys.argv[2] if len(sys.argv) > 2 else "ntsc-final"
    rom, rows = texheader.load(region)
    n = 0
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["model", "texnum", "half", "count", "in_imagelist"])
        import io as _io, contextlib as _ctx
        with _ctx.redirect_stdout(_io.StringIO()):
            for r in d43_emit.rows:
                if len(r) < 3 or not r[2]:
                    continue
                base = r[2].rsplit("/", 1)[-1]
                if base.endswith(".bin"):
                    base = base[:-4]
                if not d43_emit.is_model_name(base):
                    continue
                name = base
                addr, size = int(r[0]), int(r[1])
                raw = rom[addr:addr + size]
                try:
                    data = zlib.decompress(raw[2:], -15)
                except zlib.error:
                    data = raw
                seen = {}
                for k in range(len(data) // 8):
                    w0, w1 = struct.unpack_from(">II", data, k * 8)
                    if (w0 >> 24) != 0xC0:
                        continue
                    lo = w1 & 0xFFF
                    if lo:
                        seen[(lo, "lo")] = seen.get((lo, "lo"), 0) + 1
                    hi = (w1 >> 12) & 0xFFF
                    if hi:
                        seen[(hi, "hi")] = seen.get((hi, "hi"), 0) + 1
                for (tn, half), cnt in sorted(seen.items()):
                    inlist = 1 if (tn < len(rows) and rows[tn][1] >= 5) else 0
                    w.writerow([name, tn, half, cnt, inlist])
                    n += 1
    print("wrote %s (%d rows, %s)" % (out, n, region))


if __name__ == "__main__":
    main()
