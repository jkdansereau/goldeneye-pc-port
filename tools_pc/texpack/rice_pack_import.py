#!/usr/bin/env python3
"""rice_pack_import.py — build the port's data/texpacks/<name>/ pack from a
GLideN64/RT64 "rice" texture pack (see D536).

A rice pack (e.g. GoldenEye-007-HD) ships per-texture PNGs named
    GOLDENEYE#<crc>#<fmt>#<siz>[#<palcrc>]_<suffix>.png
where <crc> is the RiceCRC32 of the texture's base image as it sits in RDRAM
(after decompression, 8-byte row alignment, N64 alt-row swap when the texture
has LODs).  The dumper (rice_dumper.py) computes the same identifiers for
every zlib colour-index texture in the vanilla ROM and maps them to texture
numbers.  This tool joins the two and lays out the pack as <texnum>.png files
for port/src/texpack.c to consume.

Stage 1 covers colour-index textures only (pack fmt 2 / dumper siz 0|1):
    3-field key  crc#2#<siz>   (the palette CRC is not needed — no two pack
                              textures share an image CRC, verified D536)

Usage:
    python rice_pack_import.py <rice_index.csv> <packdir> <outdir> [packname]

    <rice_index.csv>  output of rice_dumper.py
    <packdir>         directory containing the pack (GOLDENEYE#... pngs)
    <outdir>          destination, e.g. data/texpacks/GoldenEye-007-HD
    [packname]        printed in the summary; defaults to <outdir> basename
"""
import sys, os, csv, shutil, glob

SUFFIXES = ("_ciByRGBA.png", "_all.png")


def pack_key(fname):
    """'GOLDENEYE#<crc>#<fmt>#<siz>[#pal]_x.png' -> '<crc>#<fmt>#<siz>'."""
    b = os.path.basename(fname)
    if not b.upper().startswith("GOLDENEYE#"):
        return None
    if not any(b.endswith(s) for s in SUFFIXES):
        return None
    parts = b.split("#")
    if len(parts) < 4:
        return None
    return "#".join(parts[1:4]).lower()


def main():
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        sys.exit(2)
    indexcsv, packdir, outdir = sys.argv[1:4]
    packname = sys.argv[4] if len(sys.argv) == 5 else os.path.basename(outdir.rstrip("/\\"))

    key2tns = {}   # 3-field key -> [texnum, ...] (identical ROM textures share a key)
    for row in csv.DictReader(open(indexcsv, newline="")):
        key = f"{row['crc']}#2#{row['siz']}"
        key2tns.setdefault(key, []).append(int(row["texnum"]))

    os.makedirs(outdir, exist_ok=True)
    pngs = glob.glob(os.path.join(packdir, "**", "GOLDENEYE#*.png"), recursive=True)
    n_written = 0
    n_ci = 0
    unmatched = []
    seen = set()
    for p in pngs:
        key = pack_key(p)
        if key is None:
            continue
        fmt = key.split("#")[1]
        if fmt != "2":            # stage 1: colour-index only
            continue
        n_ci += 1
        tns = key2tns.get(key)
        if not tns or key in seen:
            unmatched.append(key)
            continue
        seen.add(key)
        for tn in sorted(set(tns)):
            dst = os.path.join(outdir, f"{tn:04d}.png")
            shutil.copyfile(p, dst)
            n_written += 1

    print(f"pack '{packname}' ({packdir}):")
    print(f"  CI pack textures:            {n_ci}")
    print(f"  matched -> {n_written} <texnum>.png written to {outdir} (fan-out to identical texnums included)")
    print(f"  unmatched (no vanilla texnum): {len(unmatched)}")
    if unmatched and len(unmatched) <= 20:
        for k in unmatched:
            print(f"    {k}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
