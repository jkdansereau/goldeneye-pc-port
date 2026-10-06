#!/usr/bin/env python3
"""B2 (ROADMAP #100, docs/dev/TEXPACK-PLAN.md): per-level GDL texnum census.

Walks each level's bg room display lists (same decompression pipeline as
`tools_pc/bg_gdl_census.py`) and collects the texture numbers referenced by
the G_NOOP words the room DLs carry:

  * low  12 bits of w1 = the texnum (tex.c:855, `case G_NOOP:
    texnum = in->words.w1 & 0xfff`);
  * high 12 bits of w1 = the second texnum for TEXTURETYPE_DETAIL words
    (tex.c:919, `texnum2 = (in->words.w1 >> 12) & 0xfff`), recorded when
    non-zero (half=hi).

Each (level, texnum) is enriched with the ROM image geometry from
`texheader` (fmt, siz, w, h, zlib flag).

Tile geometry (ul_s / ul_t / tile_w / tile_h from gsDPSetTile) is NOT in
the authored bg DLs: texLoad emits the tile commands at room load from the
image geometry (tex.c texWriteLoadToTmemAddr / texTrySetTileState), and
the tmem offset is a runtime texpool-placement detail. The static
envelope the join can use is (fmt, siz, w, h); bg textures are drawn with
full wrap, so B3's tile-rect signal is the image w/h plus the draw count.

Shared pool: texnums are global (g_TexSharedPool) -- a level's set is a
VIEW on one global numbering. The join (B3) is on texnum identity; the
level only scopes the candidate set and breaks ties. This CSV records the
per-level view; the union is derived from it.

The level table mirrors `port/src/main.c` kSoloLevels (the -level_XX
numbers) and `src/game/bg.c` levelinfotable (LEVELID -> bg seg):

    flag  level     bg seg
    33    Dam       bg_dam_all_p
    34    Facility  bg_ark_all_p
    35    Runway    bg_run_all_p
    36    Surface   bg_sevx_all_p
    09    Bunker1   bg_sev_all_p
    20    Silo      bg_silo_all_p
    26    Frigate   bg_dest_all_p
    22    Statue    bg_stat_all_p
    24    Archives  bg_arch_all_p
    29    Streets   bg_pete_all_p
    30    Depot     bg_depo_all_p
    25    Train     bg_tra_all_p
    37    Jungle    bg_jun_all_p
    39    Caverns   bg_cave_all_p
    28    Aztec     bg_azt_all_p

plus the two boss-variant levels that share segs (09's boss twin 27
Bunker2 = bg_sevb_all_p, 36's twin 43 Surface2 = bg_sevx_all_p) so the
Bunker/Surface folder ambiguity can be checked against both.

Usage:
    python tools_pc/texpack/level_census.py [out.csv] [region]
    out.csv defaults to scratch/level_texnum_census.csv (repo root),
    region to ntsc-final.
"""
import collections
import csv
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
import bg_gdl_census as census  # noqa: E402
import texheader  # noqa: E402

LEVELS = [
    # (flag, level, bg seg basename, note)
    ("33", "Dam", "bg_dam_all_p", ""),
    ("34", "Facility", "bg_ark_all_p", ""),
    ("35", "Runway", "bg_run_all_p", ""),
    ("36", "Surface", "bg_sevx_all_p", ""),
    ("09", "Bunker1", "bg_sev_all_p", ""),
    ("27", "Bunker2", "bg_sevb_all_p", "boss twin of 09"),
    ("20", "Silo", "bg_silo_all_p", ""),
    ("26", "Frigate", "bg_dest_all_p", ""),
    ("22", "Statue", "bg_stat_all_p", ""),
    ("24", "Archives", "bg_arch_all_p", ""),
    ("29", "Streets", "bg_pete_all_p", ""),
    ("30", "Depot", "bg_depo_all_p", ""),
    ("25", "Train", "bg_tra_all_p", ""),
    ("37", "Jungle", "bg_jun_all_p", ""),
    ("39", "Caverns", "bg_cave_all_p", ""),
    ("28", "Aztec", "bg_azt_all_p", ""),
    ("43", "Surface2", "bg_sevx_all_p", "boss twin of 36 (same seg)"),
]

G_NOOP = 0xC0


def level_texnums(seg, region):
    """{(texnum, half): (draws, set(rooms))} for one bg seg."""
    data = census.load_rom_file(seg, region)
    rooms, _off = census.read_rooms(data)
    hits = collections.defaultdict(lambda: [0, set()])
    for i in range(1, len(rooms)):
        csz_pri, csz_sec = census.blob_sizes(rooms, i)
        for off_raw, csz in ((rooms[i][1], csz_pri), (rooms[i][2], csz_sec)):
            if not off_raw or csz <= 2:
                continue
            gdl = census.inflate_blob(data, census.seg_off(off_raw), csz)
            if gdl is None or isinstance(gdl, tuple):
                continue
            for k in range(len(gdl) // 8):
                w0, w1 = struct.unpack_from(">II", gdl, k * 8)
                if (w0 >> 24) != G_NOOP:
                    continue
                lo = w1 & 0xFFF
                if lo:
                    hits[(lo, "lo")][0] += 1
                    hits[(lo, "lo")][1].add(i)
                hi = (w1 >> 12) & 0xFFF
                if hi:
                    hits[(hi, "hi")][0] += 1
                    hits[(hi, "hi")][1].add(i)
    return hits


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "scratch", "level_texnum_census.csv")
    region = sys.argv[2] if len(sys.argv) > 2 else "ntsc-final"
    rom, rows = texheader.load(region)
    # zlib-compressed (CI) rows have no w/h in the 5-byte header; the CI
    # census (scratch/rice_ci_fresh.csv: texnum,crc,fmt,siz,palcrc,w,h) has
    # them. Non-zlib rows get w/h from the header itself.
    ci_dims = {}
    p = os.path.join(ROOT, "scratch", "rice_ci_fresh.csv")
    if os.path.exists(p):
        for r in csv.DictReader(open(p)):
            ci_dims[int(r["texnum"])] = (int(r["w"]), int(r["h"]))
    n = 0
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["level_flag", "level", "bg_seg", "note", "texnum", "half",
                    "draws", "rooms", "fmt", "siz", "w", "h", "zlib"])
        for flag, level, seg, note in LEVELS:
            hits = level_texnums(seg, region)
            for (tn, half), (draws, rooms) in sorted(hits.items()):
                fmt = siz = iw = ih = zl = ""
                if tn < len(rows):
                    off, size = rows[tn]
                    if size >= 5:
                        d = texheader.parse(rom[off:off + 5])
                        fmt, siz, zl = d["gbi_fmt"], d["gbi_siz"], d["zlib"]
                        if d["zlib"]:
                            iw, ih = ci_dims.get(tn, ("", ""))
                        else:
                            iw, ih = d.get("width", ""), d.get("height", "")
                w.writerow([flag, level, seg, note, tn, half, draws, len(rooms),
                            fmt, siz, iw, ih, zl])
                n += 1
            print("%s %-9s %s: %d distinct (texnum, half) pairs" %
                  (flag, level, seg, len(hits)))
    print("wrote %s (%d rows, %s)" % (out, n, region))


if __name__ == "__main__":
    main()
