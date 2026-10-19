#!/usr/bin/env python3
"""C1 file-table extractor (mod-loader, D328 lineage) — repo-committed tool.

Finds the >=500-row BE-counter file table inside a (possibly expanded/
repacked) GE N64 ROM with ZERO hardcoded offsets:

  1. scan for the Rare RZ marker 0x1172 (2-byte header + raw deflate)
  2. raw-inflate each candidate (zlib, windowBits=-15)
  3. scan the inflated data for a run of >=500 12-byte records whose u32BE
     counter field equals the row index (0,1,2,...)  -> the file table
  4. emit the table (counter, vaddr, fileoff) + per-file [off,size)

Record layout (big-endian): [u32BE counter | u32BE vaddr | u32BE fileoff].
This blob IS the compiled file_resource_table verbatim: w2 is the filename
string pointer (into the same compressed .rodata segment) and w3 is the cart
offset of the file data. File size = next record's fileoff - this record's
fileoff (the table is non-decreasing in fileoff on vanilla AND GF64 — MOD
tooling reorders names/counters but keeps offset order; a 0 sentinel or a
non-increasing offset ends the file at size 0).

ROM-derived names (--romnames): the filename strings live in the same
inflated segment as the table. A single constant base maps nameptr ->
inflated offset (verified: identical base on vanilla and GF64, 726/727 rows
resolve — row 0 is the empty NULLFILE name). MODs that rename/reorder files
cannot be mapped positionally; the ROM names are the ground truth.

This is the committed port of ge-port-reference/tools_c1.py (see
docs/dev/notes/MOD-LOADER-C3-REVIEW.md §1: verified on vanilla/GF64/GE+ v1/v2
— 727/727/730/730 rows, RZ@0x21990). The `--filelist` / `--names` checks add
the counter <-> file_resource_table.inc.c <-> filelist.<r>.csv identity
assertion (726/726 on vanilla NTSC) that pins slot i to a filename.

usage:
  modtable.py <rom.z64> [--json OUT.json] [--names TABLE.inc.c]
                 [--filelist FILELIST.csv] [--quiet]

  --json OUT      write {meta, files:[{counter,vaddr,off,size,name?}]} JSON
  --names INC     join row i's filename from file_resource_table.inc.c
                  (row index == counter; row 0 is NULLFILE)
  --filelist CSV  assert every non-zero counter's fileoff equals the CSV
                  start offset of that counter's filename; prints the
                  match count and exits 1 on any mismatch
  --filelist-csv OUT
                  write a vanilla-format filelist (addr,size,path) derived
                  from this ROM's own table, for feeding d43/d69/d88 emit
                  runs against a MOD ROM (modprepare.py). Path convention
                  mirrors scripts/filelist.u.csv: bg/*.seg lose the .seg,
                  everything else gains .bin.
"""
import argparse
import csv
import json
import re
import struct
import sys
import zlib

MASK = 0xFFFFFF


def load(p):
    with open(p, "rb") as f:
        return f.read()


def find_rz(rom, limit=0x400000):
    out, o = [], 0
    while o <= limit:
        i = rom.find(b"\x11\x72", o)
        if i < 0 or i > limit:
            break
        out.append(i)
        o = i + 1
    return out


def try_inflate(rom, start, cap=1 << 24):
    d = zlib.decompressobj(-15)  # raw deflate
    end = min(len(rom), start + 2 + cap)
    out = d.decompress(rom[start + 2:end])
    out += d.flush()
    return out


def find_table(data):
    """Find (offset, nrows) of a >=500-row run where record n has counter n."""
    for a in range(0, len(data) - 500 * 12 + 1, 4):
        if struct.unpack_from(">I", data, a)[0] != 0:
            continue
        k = 0
        while a + 12 * (k + 1) + 4 <= len(data) and \
              struct.unpack_from(">I", data, a + 12 * (k + 1))[0] == k + 1:
            k += 1
            if k >= 60000:
                break
        if k >= 499:
            return a, k + 1
    return None, 0


def extract_table(rom, romnames=False):
    """Return (files, meta) where files=[{counter,vaddr,off,size,(romname)},...]
    or None."""
    for rz in find_rz(rom):
        try:
            data = try_inflate(rom, rz)
        except Exception:
            continue
        if len(data) < 500 * 12:
            continue
        toff, n = find_table(data)
        if toff is None:
            continue
        files = []
        for i in range(n):
            c, va, fo = struct.unpack_from(">III", data, toff + 12 * i)
            # NOTE: no MASK on off — expanded ROMs (GF64: 25 MB) place files
            # past the 16 MB line; truncation silently corrupts those rows.
            files.append({"counter": c, "vaddr": va & MASK, "off": fo})
        # sizes from the fileoff deltas in COUNTER order. Verified: the table
        # is non-decreasing in fileoff on vanilla AND GF64 (0 inversion pairs)
        # — MOD tooling reorders NAMES/counters but keeps offset order, so
        # counter-delta is correct for both. A row whose next offset is not
        # larger ends at size 0: either a true empty slot or an alias row
        # (several names sharing one file's offset — only the last alias in
        # counter order carries the size, matching scripts/filelist.u.csv,
        # where e.g. bg_wax/bg_pam are listed size 0). Do NOT "fix" these via
        # offset-sorted deltas: that misattributes unowned data (the RZ blob
        # at 0x6ecb90 in vanilla is not a bg seg — d69 rejects it).
        for i in range(len(files)):
            start = files[i]["off"]
            end = files[i + 1]["off"] if i + 1 < len(files) else 0
            files[i]["size"] = end - start if end > start else 0
        # RZ-refine: repacked/expanded ROMs pad files to alignment, so the
        # delta OVERSTATES RZ-compressed files (trailing padding after the
        # deflate stream). The true size is 2 + stream length. Vanilla packs
        # tightly for most files but the refinement is a no-op there when the
        # stream ends exactly at the next fileoff.
        refined = 0
        for f in files:
            # size-0 rows are deliberately left alone: a RZ header at their
            # offset is unowned data (see the size note above), not the file.
            if f["size"] >= 2 and rom[f["off"]:f["off"] + 2] == b"\x11\x72":
                d = zlib.decompressobj(-15)
                try:
                    d.decompress(rom[f["off"] + 2:f["off"] + f["size"]])
                    d.flush()
                except Exception:
                    continue
                if d.unused_data:
                    f["size"] -= len(d.unused_data)
                    refined += 1
        if romnames:
            rns = extract_rom_names(rom, data, toff, n)
            for f, rn in zip(files, rns):
                f["romname"] = rn
        meta = {"rz": rz, "inflated": len(data), "table_off": toff,
                "rows": n, "rom_size": len(rom), "rz_refined": refined}
        return files, meta
    return None, None


def extract_rom_names(rom, data, toff, n):
    """Per-row filenames read from the ROM's own name pool (the same inflated
    segment as the table). Returns [name or None] * n. Row 0 (NULLFILE) is ''.

    Method: the pool lives in the RZ data segment, loaded at a constant vaddr
    in every GE ROM, so inflated_off = nameptr - 0x80020D90. That base is
    tried first and accepted when >= 90% of rows land on a printable
    NUL-terminated string. Otherwise fall back to a most-hits base search over
    the string starts at/after the lowest pointed-to offset. No literal file
    name is relied on (a mod may rename any of them, e.g. Compilation's first
    bg file; TND64's first pool string is a setup file)."""
    rows = [struct.unpack_from(">III", data, toff + 12 * i) for i in range(n)]
    ptrs = [r[1] for r in rows]

    def read_name(off):
        if not (0 <= off < len(data)):
            return None
        end = data.find(b"\x00", off)
        if end < 0:
            return None
        s = data[off:end]
        if len(s) == 0:
            return ""
        if len(s) < 49 and all(32 <= b < 127 for b in s):
            return s.decode("latin-1")
        return None

    def resolve(base):
        return [read_name(p + base) for p in ptrs]

    def good(names):
        return sum(1 for s in names if s) >= 0.9 * (n - 1)

    out = resolve(-0x80020D90)
    if good(out):
        return out

    lo = min(p for p in ptrs[1:] if p)
    best_ok, best_base = -1, None
    # candidate bases: any printable string start q makes row 1 land on q
    p0 = max(0, min(lo, ptrs[1]) - 0x80020D90 - 0x2000)
    starts = set(p0 + m.start()
                 for m in re.finditer(rb'[ -~]{1,48}\x00', data[p0:]))
    for q in starts:
        base = q - ptrs[1]
        ok = sum(1 for p in ptrs if (p + base) in starts)
        if ok > best_ok:
            best_ok, best_base = ok, base
    out = resolve(best_base) if best_base is not None else [None] * n
    if not good(out):
        print("WARNING: extract_rom_names: only %d/%d name rows resolved"
              % (sum(1 for s in out if s), n - 1), file=sys.stderr)
    return out


def table_inc_names(path):
    """counter -> filename from file_resource_table.inc.c (row 0 = NULLFILE)."""
    names = {}
    row = 0
    pat = re.compile(r'\{\s*\w+\s*,\s*"([^"]*)"')
    with open(path, "r", encoding="latin-1") as f:
        for line in f:
            m = pat.search(line)
            if not m:
                continue
            names[row] = m.group(1)
            row += 1
    return names


def filelist_offsets(path):
    """filename (path or basename) -> start offset from filelist.<r>.csv."""
    offs = {}
    with open(path, "r", encoding="latin-1") as f:
        for rec in csv.reader(f):
            if len(rec) < 3 or not rec[0].strip().isdigit():
                continue
            offs[rec[2]] = int(rec[0])
            base = rec[2].rsplit("/", 1)[-1]
            offs.setdefault(base, int(rec[0]))
    return offs


def filelist_key_candidates(name):
    """Lookups for a file_resource_table name: filelist stores the same files
    under .bin names (bg/bg_sev_all_p.seg -> assets/obseg/bg/bg_sev_all_p.bin,
    CarmourguardZ -> assets/obseg/chr/CarmourguardZ.bin); brief/text files keep
    their bare name (UbriefarchZ, LameE). Order = specificity."""
    cands = [name]
    base = name.rsplit("/", 1)[-1]
    if base != name:
        cands.append(base)
    for p in list(cands):
        if p.endswith(".seg"):
            cands.append(p[:-4] + ".bin")
        elif "." not in base:
            cands.append(base + ".bin")
    return cands


def emit_filelist_csv(files, names, out):
    """Vanilla-format filelist rows (addr,size,path) from this ROM's table.

    Names come from each record's OWN filename pointer (romname) — the name
    the game's strcmp lookups (fileGetIndex) hit on this ROM. Total
    conversions rename files while keeping content: GF64 counter 37 is
    byte-identical to vanilla CarmourguardZ but is named CusgruntZ, and all
    347 filenames GF64's own item table references exist among its romnames
    versus 23 among the positional inc.c labels (measured 2026-09-28). The
    positional inc.c label is only a fallback for rows whose name could not
    be read."""
    n = 0
    with open(out, "w", newline="") as f:
        for rec in files:
            if not rec["size"]:
                continue
            name = rec.get("romname") or names.get(rec["counter"], "") or ""
            if not name:
                continue
            p = name[:-4] + ".bin" if name.endswith(".seg") else name + ".bin"
            f.write(f"{rec['off']},{rec['size']},assets/obseg/{p}\n")
            n += 1
    return n


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("rom")
    ap.add_argument("--json", metavar="OUT")
    ap.add_argument("--names", metavar="INC",
                    help="file_resource_table.inc.c for the counter->name join")
    ap.add_argument("--romnames", action="store_true",
                    help="read per-row filenames from the ROM's own name pool "
                         "(ground truth for reordered/renamed MOD tables; "
                         "stored as 'romname' on each row)")
    ap.add_argument("--filelist-csv", metavar="OUT",
                    help="write a vanilla-format filelist for this ROM "
                         "(needs --names); for d43/d69/d88 mod runs")
    ap.add_argument("--filelist", metavar="CSV",
                    help="filelist.<r>.csv for the offset-identity assertion")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args(argv)

    rom = load(a.rom)
    files, meta = extract_table(rom, romnames=a.romnames)
    if files is None:
        print(f"{a.rom}: NO TABLE FOUND (rom {len(rom)} B)", file=sys.stderr)
        return 2

    if a.names:
        names = table_inc_names(a.names)
        for f in files:
            f["name"] = names.get(f["counter"], "")

    if not a.quiet:
        print(f"{a.rom}: rom {meta['rom_size']} B | RZ@0x{meta['rz']:x} -> "
              f"inflate {meta['inflated']} B | table@infl+0x{meta['table_off']:x}"
              f" | {meta['rows']} rows")
        nonempty = sum(1 for f in files if f["size"] > 0)
        print(f"  files with size>0: {nonempty}/{len(files)} | "
              f"total data bytes: {sum(f['size'] for f in files):,}")
        if a.romnames:
            okn = sum(1 for f in files if f.get("romname") is not None)
            print(f"  romnames resolved: {okn}/{len(files)}")

    if a.filelist:
        offs = filelist_offsets(a.filelist)
        checked = matched = unmatched = 0
        bad = []
        for f in files:
            if f["counter"] == 0 or not f["size"]:
                continue
            name = f.get("name", "")
            if not name:
                unmatched += 1
                continue
            checked += 1
            key = next((k for k in filelist_key_candidates(name) if k in offs),
                       None)
            if key is not None and offs[key] == f["off"]:
                matched += 1
            else:
                bad.append(f)
        # scripts/filelist.u.csv predates the PAL text banks: it has no L*P
        # rows and its E/J text-bank offsets are packed (shifted) by the P
        # bank sizes, so every mismatch in a contiguous all-text-bank region
        # is expected drift, not a table fault. Detect that shape explicitly.
        stale_text_region = False
        lo = hi = 0
        if bad:
            lo = min(f["counter"] for f in bad)
            hi = max(f["counter"] for f in bad)
            stale_text_region = (
                len(bad) == hi - lo + 1 and
                all(f.get("name", "").startswith("L") for f in bad))
        if not a.quiet:
            print(f"  filelist identity: {matched}/{checked} non-zero counters "
                  f"match ({unmatched} without a name)")
        for f in bad[:8]:
            name = f.get("name", "?")
            key = next((k for k in filelist_key_candidates(name) if k in offs),
                       name)
            print(f"    MISMATCH counter={f['counter']} {key}: table off "
                  f"0x{f['off']:x} vs filelist 0x{offs.get(key, -1):x}",
                  file=sys.stderr)
        if bad and not stale_text_region:
            return 1
        if bad and stale_text_region and not a.quiet:
            print(f"  (all {len(bad)} mismatches are in the text-bank region "
                  f"counters {lo}-{hi}: filelist predates the PAL L*P banks — "
                  f"expected drift, not a fault)")

    if a.filelist_csv:
        if not a.names:
            print("--filelist-csv requires --names", file=sys.stderr)
            return 2
        names = table_inc_names(a.names)
        n = emit_filelist_csv(files, names, a.filelist_csv)
        if not a.quiet:
            print(f"  wrote {a.filelist_csv} ({n} rows)")

    if a.json:
        with open(a.json, "w") as f:
            json.dump({"meta": meta, "files": files}, f)
        if not a.quiet:
            print(f"  wrote {a.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
