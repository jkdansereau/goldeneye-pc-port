#!/usr/bin/env python3
"""modtextures — extract a mod ROM's texture table (g_Textures) for rommod.

The texture table is NOT loose in the ROM: g_Textures[] lives in the game
.data segment, which ships RZ-compressed (the same 0x1172 segment C1 inflates
for the file table; NTSC vanilla: inflated offset 0x28570 = vaddr
0x80049300). A raw ROM scan can never find it.

Vanilla layout: 8-byte entries, word0 = hitSound:4 | hitTexture:4 | size:24,
word1 = detail flags; a size of 0xFFFF terminates. image_entries_load() turns
sizes into cumulative offsets into the images band (_imagesSegmentRomStart).

Mods may re-pack the table. Goldfinger 64 (measured 2026-09-28): same
address, but 4-byte entries (flags word dropped) holding 3915 textures, size
in bits 0-22 with bit 23 used as a flag on 8 entries, and the images band
moved to ROM 0xEAE714. Both entry strides are detected, never assumed.

The images band base is located by content: a mod keeps (most of) vanilla's
textures, so vanilla texture bytes are searched for in the mod ROM and the
implied base is verified against every same-size entry.

Output (mod.json "textures" object, consumed by port/src/rommod.c):
  band_off   ROM offset of the mod's images band
  band_size  sum of all entry sizes
  words      one u32 per texture: (hit byte << 24) | size (flag bit masked)

usage:
  modtextures.py --base BASE.z64 --mod MOD.z64 [--manifest mods/X/mod.json]
"""
import argparse
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import modtable  # noqa: E402  (find_rz / try_inflate)

SENTINEL = 0xFFFF
MIN_ENTRIES = 500


def data_segment(rom):
    """Inflated .data segment: the RZ segment holding the C1 file table."""
    for rz in modtable.find_rz(rom):
        try:
            data = modtable.try_inflate(rom, rz)
        except Exception:
            continue
        if len(data) > 0x10000 and modtable.find_table(data)[0] is not None:
            return data
    return None


def walk(data, off, stride, sizemask):
    """Entries from `off` up to the 0xFFFF sentinel, or None if implausible."""
    out = []
    while off + 4 <= len(data):
        w = struct.unpack_from(">I", data, off)[0]
        if w & 0xFFFFFF == SENTINEL:
            return out
        s = w & sizemask
        if s == 0 or s >= 0x10000:
            return None
        out.append(w)
        off += stride
    return None


def find_table(data):
    """(offset, stride, words) of the longest plausible texture table.

    Sizes are checked with the flag bit (23) masked; the words keep it so the
    caller can report it. Sentinel-anchored: scan for the 0xFFFF terminator
    and walk backwards at each candidate stride."""
    best = None
    for s in range(0, len(data) - 4, 4):
        if struct.unpack_from(">I", data, s)[0] & 0xFFFFFF != SENTINEL:
            continue
        for stride in (8, 4):
            n, o = 0, s - stride
            while o >= 0:
                sz = struct.unpack_from(">I", data, o)[0] & 0x7FFFFF
                if sz == 0 or sz >= 0x10000:
                    break
                n += 1
                o -= stride
            if n >= MIN_ENTRIES and (best is None or n > best[2]):
                best = (o + stride, stride, n)
    if not best:
        return None
    off, stride, n = best
    words = [struct.unpack_from(">I", data, off + i * stride)[0]
             for i in range(n)]
    return off, stride, words


def locate_band(base_rom, van_band, van_sizes, mod_rom, mod_sizes):
    """ROM offset of the mod's images band, verified by content."""
    van_off = [0]
    for s in van_sizes:
        van_off.append(van_off[-1] + s)
    mod_off = [0]
    for s in mod_sizes:
        mod_off.append(mod_off[-1] + s)
    same = [i for i in range(min(len(van_sizes), len(mod_sizes)))
            if van_sizes[i] == mod_sizes[i] and van_sizes[i] >= 64]

    def verify(base):
        hits = 0
        for i in same:
            a = base_rom[van_band + van_off[i]:van_band + van_off[i + 1]]
            b = mod_rom[base + mod_off[i]:base + mod_off[i + 1]]
            hits += a == b
        return hits

    # Try the first few same-size textures as anchors (a mod may have
    # replaced any single one of them).
    for i in same[:32]:
        pat = base_rom[van_band + van_off[i]:van_band + van_off[i + 1]]
        at = mod_rom.find(pat)
        while at >= 0:
            base = at - mod_off[i]
            if base >= 0:
                hits = verify(base)
                if hits >= 0.9 * len(same):
                    return base, hits, len(same)
            at = mod_rom.find(pat, at + 1)
    return None


def extract(base_rom, mod_rom, region="ntsc-final", log=print, van_root=None):
    """Return the mod.json "textures" dict, or None if the mod's texture
    table and band are identical to vanilla (nothing to patch)."""
    vdata, mdata = data_segment(base_rom), data_segment(mod_rom)
    if vdata is None or mdata is None:
        raise SystemExit("modtextures: .data segment not found")
    vt, mt = find_table(vdata), find_table(mdata)
    if vt is None or mt is None:
        raise SystemExit("modtextures: texture table not found "
                         f"(vanilla={vt is not None}, mod={mt is not None})")
    voff, vstride, vwords = vt
    moff, mstride, mwords = mt
    log(f"  textures: vanilla {len(vwords)} @ data+0x{voff:X} stride "
        f"{vstride}; mod {len(mwords)} @ data+0x{moff:X} stride {mstride}")

    vsizes = [w & 0xFFFFFF for w in vwords]
    msizes = [w & 0x7FFFFF for w in mwords]
    van_band = vanilla_band(region, van_root)

    if (mstride == vstride and mwords == vwords):
        log("  textures: table identical to vanilla - nothing to patch")
        return None

    r = locate_band(base_rom, van_band, vsizes, mod_rom, msizes)
    if r is None:
        raise SystemExit("modtextures: mod images band not found by content")
    band, hits, total = r
    band_size = sum(msizes)
    if band + band_size > len(mod_rom) + 0x20:
        raise SystemExit("modtextures: mod band overruns the mod ROM")
    flagged = sum(1 for w in mwords if w & 0x800000)
    log(f"  textures: mod band @ ROM 0x{band:X} (+0x{band_size:X}); "
        f"{hits}/{total} same-size textures byte-identical; "
        f"{flagged} entries carry bit-23 flag (masked)")
    return {
        "band_off": band,
        "band_size": band_size,
        "stride": mstride,
        "words": [(w & 0xFF000000) | (w & 0x7FFFFF) for w in mwords],
    }


REGION_SHORT = {"ntsc-final": "u", "pal-final": "e", "jpn-final": "j"}


def vanilla_band(region, root=None):
    """Vanilla images band ROM offset = the build's own
    _imagesSegmentRomStart (port/src/romassets_<r>.s, cart base 0x10000000).
    A build constant, not a guess: header-plausibility scans false-positive
    on non-image data. `root` = the tree the build's port/src/ lives in
    (the repo root by default; the bundle's vendor/ tree when frozen)."""
    path = os.path.join(root or os.path.dirname(HERE), "port", "src",
                        f"romassets_{REGION_SHORT[region]}.s")
    with open(path) as f:
        for line in f:
            if line.startswith(".set _imagesSegmentRomStart,"):
                return int(line.split(",")[1], 0) - 0x10000000
    raise SystemExit(f"modtextures: _imagesSegmentRomStart not in {path}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base", required=True)
    ap.add_argument("--mod", required=True)
    ap.add_argument("--region", default="ntsc-final")
    ap.add_argument("--manifest",
                    help="add/replace the \"textures\" key in this mod.json")
    a = ap.parse_args(argv)
    base_rom, mod_rom = modtable.load(a.base), modtable.load(a.mod)
    tex = extract(base_rom, mod_rom, a.region)
    if a.manifest:
        with open(a.manifest) as f:
            m = json.load(f)
        if tex is None:
            m.pop("textures", None)
        else:
            m["textures"] = tex
        with open(a.manifest, "w", newline="\n") as f:
            json.dump(m, f, indent=1)
            f.write("\n")
        print(f"  wrote textures into {a.manifest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
