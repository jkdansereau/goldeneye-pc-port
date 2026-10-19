#!/usr/bin/env python3
"""LOD_FRACTION combiner census (RDP-LOD-PLAN Part B).

Walks every bg room blob (same walker as bg_lod_audit.py) and lists each
distinct G_SETCOMBINE whose cycle-1 or cycle-2 inputs read LOD_FRACTION, with
the other-mode state (TEXTLOD bit 16, cycle type) it was set under and counts
per level. Prints the decoded cycle formulas so a human can tell the
TEXEL0/TEXEL1 level blend from any other use.

Standard G_SETCOMBINE layout (port/fast3d/gfx_pc.cpp G_SETCOMBINE decode):
  w0 = a0(4)<<20 | c0(5)<<15 | Aa0(3)<<12 | Ac0(3)<<9 | a1(4)<<5 | c1(5)
  w1 = b0(4)<<28 | b1(4)<<24 | Aa1(3)<<21 | Ac1(3)<<18 | d0(3)<<15 |
       Ab0(3)<<12 | Ad0(3)<<9 | d1(3)<<6 | Ab1(3)<<3 | Ad1(3)

Usage: python tools_pc/lod_fraction_census.py [level ...]   (no args: all)
"""
import collections
import contextlib
import io
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))

import bg_gdl_census as census

G_SETCOMBINE = 0xFC
RGB_A = ["COMBINED", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "1", "NOISE"] + ["0"] * 8
RGB_B = ["COMBINED", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "KEYCENTER", "K4"] + ["0"] * 8
RGB_C = ["COMBINED", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "KEYSCALE", "COMBINED_A",
         "TEXEL0_A", "TEXEL1_A", "PRIM_A", "SHADE_A", "ENV_A", "LOD_FRAC", "PRIM_LOD_FRAC", "K5"] + ["0"] * 16
RGB_D = ["COMBINED", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "1", "0"]
A_ABD = ["COMBINED", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "1", "0"]
A_C = ["LOD_FRAC", "TEXEL0", "TEXEL1", "PRIM", "SHADE", "ENV", "PRIM_LOD_FRAC", "0"]


def decode(w0, w1):
    a0, c0 = (w0 >> 20) & 15, (w0 >> 15) & 31
    Aa0, Ac0 = (w0 >> 12) & 7, (w0 >> 9) & 7
    a1, c1 = (w0 >> 5) & 15, w0 & 31
    b0, b1 = (w1 >> 28) & 15, (w1 >> 24) & 15
    Aa1, Ac1 = (w1 >> 21) & 7, (w1 >> 18) & 7
    d0, Ab0, Ad0 = (w1 >> 15) & 7, (w1 >> 12) & 7, (w1 >> 9) & 7
    d1, Ab1, Ad1 = (w1 >> 6) & 7, (w1 >> 3) & 7, w1 & 7
    cyc1 = ("(%s - %s) * %s + %s" % (RGB_A[a0], RGB_B[b0], RGB_C[c0], RGB_D[d0]),
            "(%s - %s) * %s + %s" % (A_ABD[Aa0], A_ABD[Ab0], A_C[Ac0], A_ABD[Ad0]))
    cyc2 = ("(%s - %s) * %s + %s" % (RGB_A[a1], RGB_B[b1], RGB_C[c1], RGB_D[d1]),
            "(%s - %s) * %s + %s" % (A_ABD[Aa1], A_ABD[Ab1], A_C[Ac1], A_ABD[Ad1]))
    uses = (c0 == 13 or c1 == 13, Ac0 == 0 or Ac1 == 0)   # (rgb c-slot, alpha c-slot)
    return cyc1, cyc2, uses


def walk(gdl):
    omh = 0
    for k in range(len(gdl) // 8):
        w0, w1 = struct.unpack_from(">II", gdl, k * 8)
        op = w0 >> 24
        if op == 0xBA:
            shift = (w0 >> 8) & 0xFF
            mask = ((1 << (w0 & 0xFF)) - 1) << shift
            omh = (omh & ~mask) | (w1 & mask)
        elif op == G_SETCOMBINE:
            yield omh, w0 & 0xFFFFFF, w1


def main():
    region = "ntsc-final"
    levels = sys.argv[1:] or None
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        import d43_emit as m
    bg_files = sorted(k for k in m.fl_by_base if k.startswith("bg_") and k != "bgx")
    if levels:
        bg_files = ["bg_%s_all_p" % l for l in levels]
    table = collections.defaultdict(collections.Counter)   # (w0,w1,tlod,cyc) -> level -> n
    total = collections.Counter()
    for name in bg_files:
        level = name[3:-6]
        try:
            data = census.load_rom_file(name, region)
        except SystemExit:
            continue
        if not data:
            continue
        rooms, _ = census.read_rooms(data)
        for i in range(1, len(rooms)):
            csz_pri, csz_sec = census.blob_sizes(rooms, i)
            for off_raw, csz in ((rooms[i][1], csz_pri), (rooms[i][2], csz_sec)):
                if not off_raw or csz <= 0:
                    continue
                out = census.inflate_blob(data, census.seg_off(off_raw), csz)
                if out is None or isinstance(out, tuple):
                    continue
                for omh, w0, w1 in walk(out):
                    total[level] += 1
                    cyc1, cyc2, uses = decode(w0, w1)
                    if not (uses[0] or uses[1]):
                        continue
                    tlod = int(bool(omh & (1 << 16)))
                    cyc = (omh >> 20) & 3
                    table[(w0, w1, tlod, cyc)][level] += 1
    print("distinct SETCOMBINEs reading LOD_FRACTION (bg rooms):")
    for (w0, w1, tlod, cyc), per in sorted(table.items(), key=lambda kv: -sum(kv[1].values())):
        cyc1, cyc2, uses = decode(w0, w1)
        print("\nw0=%06x w1=%08x TEXTLOD=%d cycletype=%d  total=%d  levels=%s" % (
            w0, w1, tlod, cyc, sum(per.values()),
            " ".join("%s:%d" % kv for kv in sorted(per.items()))))
        print("  cyc1 rgb  = %s" % cyc1[0])
        print("  cyc1 a    = %s" % cyc1[1])
        print("  cyc2 rgb  = %s" % cyc2[0])
        print("  cyc2 a    = %s" % cyc2[1])
    print("\nSETCOMBINE commands scanned per level:", dict(sorted(total.items())))


if __name__ == "__main__":
    main()
