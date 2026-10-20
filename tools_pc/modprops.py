#!/usr/bin/env python3
"""modprops — extract a ROM's model tables (props + characters) for rommod.

Two tables name every loadable model the game spawns by index:

  props  PitemZ_entries (D:8003A228): 12-B rows {ModelFileHeader*,
         char *filename, f32 scale}; headers at D:800375D0.
  chrs   c_item_entries (the "Guard List"; vanilla data+0x1D080): 20-B rows
         {ModelFileHeader*, char *filename, f32 scale, f32 pov, u8 isMale,
          u8 hasHead, pad, pad}; headers at D:8003D410.

Headers are the 32-B MODELFILEHEADER {RootNode*, Skeleton*, Switches*,
s16 numSwitches, s16 numMatrices, f32 radius, s16 numRecords,
s16 numtextures, Textures*, isLoaded}.

Vanilla keeps both tables in the RZ-compressed .data segment. GoldenEye
Setup Editor mods ("extend Guard List/Head Hat List/Objects") zero them and
ship relocated, larger copies in uncompressed ROM blocks the mod's code
copies to Expansion Pak RAM (GF64, 2026-09-28: props ROM 0x17F0000 ->
0x80708000, chrs ROM 0x17FDFC0 -> 0x80700FC0). Both are found by content:
the longest run of rows whose filename pointer resolves — for ONE constant
buffer<->vaddr delta — to a P...Z / C...Z string. Every candidate delta is
tried (a coincidental delta can put two names on string starts; taking the
first hit truncated the vanilla chr table by two rows).

Output (mod.json "props" / "chrs", consumed by port/src/rommod.c):
  rows: [{name, scale, sk, ns, nm, radius, nr, nt, (pov, male, head)}]
  vanilla_skeletons: N64 skeleton address per vanilla row (the runtime maps
                     a mod row's sk through it to our compiled skeleton)
"""
import argparse
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import modtable      # noqa: E402
import modtextures   # noqa: E402  (data_segment)

HDR = struct.Struct(">IIIhhfhhI")   # first 28 B of the 32-B header


class Spec:
    def __init__(self, key, row, prefix, valid, extra):
        self.key = key            # manifest key
        self.row = struct.Struct(row)
        self.prefix = prefix      # filename first char
        self.rx = re.compile(re.escape(prefix.encode()) +
                             rb"[A-Za-z0-9_]{1,40}Z\0")
        self.valid = valid        # (unpacked row) -> bool, beyond h/name
        self.extra = extra        # (unpacked row) -> dict of extra fields


PROPS = Spec("props", ">IIf", "P",
             lambda r: 0.0001 < r[2] < 1000.0,
             lambda r: {})
CHRS = Spec("chrs", ">IIffBBBB", "C",
            lambda r: 0.0001 < r[2] < 100.0 and r[4] < 2 and r[5] < 2,
            lambda r: {"pov": r[3], "male": r[4], "head": r[5]})


def cstr(buf, off):
    if not (0 <= off < len(buf)):
        return None
    end = buf.find(b"\0", off, off + 64)
    if end < 0:
        return None
    s = buf[off:end]
    return s.decode("latin-1") if s and all(32 <= c < 127 for c in s) \
        else None


def is_ptr(v):
    return 0x80000000 <= v < 0x80800000


def rows_at(buf, a, delta, spec):
    rows = []
    o = a
    while o + spec.row.size <= len(buf):
        r = spec.row.unpack_from(buf, o)
        nm = cstr(buf, r[1] - delta) if r[1] >= delta else None
        if not (nm and nm[0] == spec.prefix and nm[-1] == "Z" and
                is_ptr(r[0]) and spec.valid(r)):
            break
        rows.append((r, nm))
        o += spec.row.size
    return rows


def find_table(buf, spec, min_rows):
    """(delta, start, rows) of the longest `spec` table in `buf`
    (buf offset = vaddr - delta), or None."""
    starts = [m.start() for m in spec.rx.finditer(buf)]
    if not starts:
        return None
    sset = set(starts)
    sz = spec.row.size
    best = None
    a = 0
    lim = len(buf) - 2 * sz
    while a < lim:
        h, f = struct.unpack_from(">II", buf, a)
        f2 = struct.unpack_from(">I", buf, a + sz + 4)[0]
        if not (is_ptr(h) and is_ptr(f) and is_ptr(f2)):
            a += 4
            continue
        got = None
        for d in {f - q for q in starts if (f2 - (f - q)) in sset}:
            rows = rows_at(buf, a, d, spec)
            if got is None or len(rows) > len(got[2]):
                got = (d, a, rows)
        if got and (best is None or len(got[2]) > len(best[2])):
            best = got
        a += sz * len(got[2]) if got and got[2] else 4
    return best if best and len(best[2]) >= min_rows else None


def extract_rom(rom, spec, min_rows):
    data = modtextures.data_segment(rom)
    t = find_table(data, spec, min_rows) if data is not None else None
    where, buf = "data", data
    if not t:
        t, where, buf = find_table(rom, spec, min_rows), "rom", rom
    if not t:
        return None
    delta, start, rows = t
    out = []
    for r, nm in rows:
        rt, sk, sw, ns, nmx, rad, nr, nt, tx = HDR.unpack_from(
            buf, r[0] - delta)
        row = {"name": nm, "scale": r[2], "sk": sk, "ns": ns, "nm": nmx,
               "radius": rad, "nr": nr, "nt": nt}
        row.update(spec.extra(r))
        out.append(row)
    return {"where": where, "delta": delta, "start": start, "rows": out}


def extract_one(base_rom, mod_rom, spec, min_rows, log=print):
    v = extract_rom(base_rom, spec, min_rows)
    m = extract_rom(mod_rom, spec, min_rows)
    if v is None or m is None:
        raise SystemExit(f"modprops: {spec.key} table not found "
                         f"(vanilla={v is not None}, mod={m is not None})")
    vh, mh = v["rows"], m["rows"]
    log(f"  {spec.key}: vanilla {len(vh)} rows ({v['where']}); mod "
        f"{len(mh)} rows ({m['where']} @0x{m['start']:X}, vaddr delta "
        f"0x{m['delta']:X})")
    if mh == vh:
        log(f"  {spec.key}: identical to vanilla - nothing to patch")
        return None
    unknown = sorted({r["sk"] for r in mh} - {r["sk"] for r in vh})
    if unknown:
        log(f"  {spec.key}: WARNING {len(unknown)} skeleton address(es) not "
            f"used by any vanilla row: {[hex(x) for x in unknown]}")
    renamed = sum(1 for a, b in zip(vh, mh) if a["name"] != b["name"])
    log(f"  {spec.key}: {renamed} rows renamed, "
        f"{max(0, len(mh) - len(vh))} added")
    return {"vanilla_skeletons": [r["sk"] for r in vh], "rows": mh}


LEVEL_ROW = struct.Struct(">iIIfff")   # struct levelentry (bg.c, D:8004448C)


def level_table(rom):
    """levelinfotable rows [{level, bg, stan, scale, vis, unk}] from the RZ
    .data segment. Anchored by content: the row whose bg-name pointer points
    at "bg/bg_sev_all_p.seg" (Bunker 1 — first row in every GE ROM). The
    segment's vaddr is inferred the same way (pointer - string offset)."""
    data = modtextures.data_segment(rom)
    if data is None:
        return None
    delta = data_vaddr(data)
    if delta is None:
        return None
    for a in range(4, len(data) - LEVEL_ROW.size, 4):
        lid, bgp, stp = struct.unpack_from(">iII", data, a)
        if not (0 <= lid < 64 and is_ptr(bgp) and is_ptr(stp)):
            continue
        if not (cstr(data, bgp - delta) or "").startswith("bg/"):
            continue
        rows = []
        o = a
        while o + LEVEL_ROW.size <= len(data):
            lid, bgp, stp, sc, vis, unk = LEVEL_ROW.unpack_from(data, o)
            bg = cstr(data, bgp - delta) if bgp >= delta else None
            st = cstr(data, stp - delta) if stp >= delta else None
            if not (0 <= lid < 64 and bg and bg.startswith("bg/") and st):
                break
            rows.append({"level": lid, "bg": bg, "stan": st, "scale": sc,
                         "vis": vis, "unk": unk})
            o += LEVEL_ROW.size
        if len(rows) >= 10:
            return rows
    return None


def extract_levels(base_rom, mod_rom, log=print):
    """levelinfotable: per-level bg/stan file names, world scale and
    visibility. Setup Editor mods retune these per level (GF64 Dam: scale
    0.234 -> 1.0) — a mod's geometry and setup are authored at its scale."""
    v, m = level_table(base_rom), level_table(mod_rom)
    if v is None or m is None:
        log(f"  levels: table not found (vanilla={v is not None}, "
            f"mod={m is not None}) - leaving vanilla")
        return None
    changed = [r for r in m if r not in v]
    log(f"  levels: {len(m)} rows, {len(changed)} changed")
    return {"rows": m} if changed else None


# fog_tables (bgfog.c, NTSC/JP layout): 92-B pointer-free rows
#   Id u32 | BlendMultiplier, FarFog, NearFog, MaxVisRange,
#   MaxObfuscationRange, MinVisrange f32 | Intensity u32 |
#   DifferenceFromFarIntensity, FarIntensity s32 |
#   Red, Green, Blue, Clouds u8 | CloudRepeat f32 | SkyImageId s16, pad |
#   CloudRed/Green/Blue f32 | IsWater u8, pad[3] | WaterRepeat f32 |
#   WaterImageId s16, pad | WaterRed/Green/Blue, WaterConcavity f32
# The game walks it until Id == 0. Rows are emitted as field lists in this
# order (pads dropped) for port/src/rommod.c.
FOG_ROW = struct.Struct(">I6fIii4BfhH3fB3xfhH4f")
assert FOG_ROW.size == 92


def _fog_plausible(r):
    # Id: stage + ENVIRONMENTDATA token (< 1000), or 0xFFFFFFFF — a row a
    # mod disabled (GF64 does this); the lookup simply never matches it.
    return ((0 < r[0] < 1000 or r[0] == 0xFFFFFFFF) and
            0.0 < r[1] <= 1000.0 and 0.0 < r[2] <= 200000.0)


def fog_table(rom):
    """fog_tables rows (field tuples, incl. the Id-0 terminator) from the RZ
    .data segment: the longest run of plausible 92-B rows ending in Id 0."""
    data = modtextures.data_segment(rom)
    if data is None:
        return None
    best = None
    a = 0
    while a + FOG_ROW.size <= len(data):
        rows = []
        o = a
        while o + FOG_ROW.size <= len(data):
            r = FOG_ROW.unpack_from(data, o)
            if not _fog_plausible(r):
                break
            rows.append(r)
            o += FOG_ROW.size
        if rows and o + FOG_ROW.size <= len(data) and \
                FOG_ROW.unpack_from(data, o)[0] == 0 and \
                (best is None or len(rows) > len(best)):
            best = rows + [FOG_ROW.unpack_from(data, o)]
        a = o + 4 if rows else a + 4
    return best if best and len(best) >= 10 else None


def _fog_fields(r):
    # drop the two u16 pad fields (indexes 16 and 23)
    return [x for i, x in enumerate(r) if i not in (16, 23)]


def extract_fog(base_rom, mod_rom, log=print):
    """Per-level fog / visibility / sky table. Setup Editor mods retune it
    per level (GF64 Dam far fog 15000 -> 8775); with vanilla fog, a mod's
    re-scaled geometry fades out to the fog colour."""
    v, m = fog_table(base_rom), fog_table(mod_rom)
    if v is None or m is None:
        log(f"  fog: table not found (vanilla={v is not None}, "
            f"mod={m is not None}) - leaving vanilla")
        return None
    log(f"  fog: vanilla {len(v)} rows, mod {len(m)} rows (incl. end), "
        f"{sum(1 for a, b in zip(v, m) if a != b)} differ")
    if m == v:
        return None
    return {"vanilla_rows": len(v), "rows": [_fog_fields(r) for r in m]}


def _s32_lists(data, o, n):
    """n consecutive -1-terminated s32 lists at data+o (values 0..4095),
    or None."""
    out = []
    for _ in range(n):
        lst = []
        while True:
            if o + 4 > len(data):
                return None
            x = struct.unpack_from(">i", data, o)[0]
            o += 4
            if x == -1:
                break
            if not (0 <= x < 4096) or len(lst) > 1024:
                return None
            lst.append(x)
        out.append(lst)
    return out


def extract_headlists(base_rom, mod_rom, chr_rows, log=print):
    """list_of_bodies / random_male_heads / random_female_heads (chr.c):
    back-to-back -1-terminated s32 lists of c_item_entries indices. A mod
    that reorders the Guard List must bring its own, or vanilla's indices
    pick arbitrary rows — GF64 then spawns bodies as heads (CbonitaZ under a
    HEAD node -> NULL head rwdata). Vanilla is found by shape (62/25/4
    entries); a binary-hacked mod keeps .data layout, so its lists are read
    at the same offset and validated against its own Guard List size."""
    vdata = modtextures.data_segment(base_rom)
    mdata = modtextures.data_segment(mod_rom)
    if vdata is None or mdata is None:
        return None
    voff = None
    for o in range(0, len(vdata) - 16, 4):
        r = _s32_lists(vdata, o, 3)
        if r and len(r[0]) >= 20 and len(r[1]) == 25 and len(r[2]) == 4:
            voff, vl = o, r
            break
    if voff is None:
        log("  headlists: vanilla lists not found - leaving vanilla")
        return None
    ml = _s32_lists(mdata, voff, 3)
    nchr = len(chr_rows) if chr_rows else 0
    if ml is None or any(not lst for lst in ml):
        log("  headlists: mod lists not at the vanilla offset - leaving "
            "vanilla (a Guard List reorder then mispicks heads)")
        return None
    # An index at or past the Guard List would, on the N64, read whatever
    # .data follows the table (TND64's male-head list holds 83 against 80
    # rows: junk floats). Drop such entries rather than reject the whole
    # list; the other rows keep the mod's order.
    if nchr:
        bad = [x for lst in ml for x in lst if x >= nchr]
        if bad:
            log(f"  headlists: WARN dropping {len(bad)} index(es) {bad} "
                f">= Guard List size {nchr} (read past the table)")
            ml = [[x for x in lst if x < nchr] for lst in ml]
    log(f"  headlists: vanilla {[len(x) for x in vl]}, mod "
        f"{[len(x) for x in ml]} entries")
    if ml == vl:
        return None
    return {"bodies": ml[0], "male_heads": ml[1], "female_heads": ml[2]}


def data_vaddr(data):
    """Load vaddr of the inflated .data segment: the delta under which a row
    pointing at "bg/bg_sev_all_p.seg" (levelinfotable's first bg name, in
    every GE ROM) is followed by two more levelinfotable rows whose bg and
    stan names also resolve. (A single-row check matches by coincidence.)"""
    # The segment loads at a constant vaddr in every GE ROM; the level rows
    # confirm it by content, so a renamed first bg file cannot break this.
    for a in range(4, len(data) - 3 * LEVEL_ROW.size, 4):
        lid, bgp, stp = struct.unpack_from(">iII", data, a)
        if not (0 <= lid < 64 and is_ptr(bgp) and is_ptr(stp)):
            continue
        base = 0x80020D90
        ok = True
        for k in range(3):
            lid, bgp, stp = struct.unpack_from(">iII", data, a + k * 24)
            bg = cstr(data, bgp - base) if bgp >= base else None
            st = cstr(data, stp - base) if stp >= base else None
            if not (bg and bg.startswith("bg/") and st and
                    st.startswith("Tbg_")):
                ok = False
                break
        if ok:
            return base
    return None


def mem_table(rom):
    """memallocstringtable (boss.c): 8-B rows {s32 id, char *string} of
    per-level memory tokens ("-ml0 -me0 -mgfx70 -mvtx50 -mt625 -ma275"),
    ending in id 0 -> {id: string}."""
    data = modtextures.data_segment(rom)
    if data is None:
        return None
    base = data_vaddr(data)
    if base is None:
        return None
    best = {}
    a = 0
    while a + 8 <= len(data):
        rows = {}
        o = a
        while o + 8 <= len(data):
            lid, sp = struct.unpack_from(">iI", data, o)
            st = cstr(data, sp - base) if is_ptr(sp) else None
            if not (0 < lid < 1000 and st and st.startswith("-m")):
                break
            rows[lid] = st
            o += 8
        if len(rows) > len(best):
            best = rows
        a = o + 4 if rows else a + 4
    return best if len(best) >= 10 else None


def extract_memstrings(base_rom, mod_rom, log=print):
    """Per-level memory tokens. Setup Editor mods built for the Expansion Pak
    raise them — GF64's -ma (room geometry heap, KB) goes 275 -> 475 on Dam
    and up to 980 elsewhere; with vanilla's, heavier mod rooms fail
    memaAlloc() and simply don't draw."""
    v, m = mem_table(base_rom), mem_table(mod_rom)
    if v is None or m is None:
        log(f"  memstrings: table not found (vanilla={v is not None}, "
            f"mod={m is not None}) - leaving vanilla")
        return None
    changed = {k: s for k, s in m.items() if v.get(k) != s}
    log(f"  memstrings: {len(m)} rows, {len(changed)} changed")
    return {"rows": [{"id": k, "tokens": s} for k, s in sorted(m.items())]} \
        if changed else None


SETUP_NAMES = 57   # setup_text_pointers[] (chraidata.c): indexed by level ID


def setup_table(rom):
    """setup_text_pointers: SETUP_NAMES words, each 0 or a pointer to a
    "Usetup..." file name, indexed by level ID. Found by content in the RZ
    .data segment (>= 20 names, index 9 = Bunker 1 non-null)."""
    data = modtextures.data_segment(rom)
    if data is None:
        return None
    delta = data_vaddr(data)
    if delta is None:
        return None
    for a in range(0, len(data) - 4 * SETUP_NAMES, 4):
        if struct.unpack_from(">I", data, a + 4 * 9)[0] == 0:
            continue
        names = []
        for k in range(SETUP_NAMES):
            p = struct.unpack_from(">I", data, a + 4 * k)[0]
            if p == 0:
                names.append(None)
            elif is_ptr(p) and (cstr(data, p - delta) or "").startswith(
                    "Usetup"):
                names.append(cstr(data, p - delta))
            else:
                names = None
                break
        if names and sum(1 for n in names if n) >= 20:
            return names
    return None


def extract_setups(base_rom, mod_rom, log=print):
    """Per-level setup file names (a Setup Editor mod renames them, so the
    compiled vanilla names would miss the mod's file table)."""
    v, m = setup_table(base_rom), setup_table(mod_rom)
    if v is None or m is None:
        log(f"  setups: table not found (vanilla={v is not None}, "
            f"mod={m is not None}) - leaving vanilla")
        return None
    changed = sum(1 for a, b in zip(v, m) if a != b)
    log(f"  setups: {SETUP_NAMES} slots, {changed} changed")
    return {"names": [n or "" for n in m]} if changed else None


def extract(base_rom, mod_rom, log=print):
    """{"props", "chrs", "levels", "fog", "headlists", "memstrings",
    "setups"} (None = vanilla)."""
    chrs = extract_one(base_rom, mod_rom, CHRS, 40, log)
    return {"props": extract_one(base_rom, mod_rom, PROPS, 100, log),
            "chrs": chrs,
            "levels": extract_levels(base_rom, mod_rom, log),
            "fog": extract_fog(base_rom, mod_rom, log),
            "headlists": extract_headlists(
                base_rom, mod_rom, chrs["rows"] if chrs else None, log),
            "memstrings": extract_memstrings(base_rom, mod_rom, log),
            "setups": extract_setups(base_rom, mod_rom, log)}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base", required=True)
    ap.add_argument("--mod", required=True)
    ap.add_argument("--manifest")
    a = ap.parse_args(argv)
    tables = extract(modtable.load(a.base), modtable.load(a.mod))
    if a.manifest:
        with open(a.manifest) as f:
            man = json.load(f)
        for k, t in tables.items():
            if t is None:
                man.pop(k, None)
            else:
                man[k] = t
        with open(a.manifest, "w", newline="\n") as f:
            json.dump(man, f, indent=1)
            f.write("\n")
        print(f"  wrote props/chrs into {a.manifest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
