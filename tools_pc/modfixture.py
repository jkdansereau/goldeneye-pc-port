#!/usr/bin/env python3
"""modfixture - build a synthetic content-carrying mod from the user's OWN base
cart (D1138).

Why this exists: the D971 cart->host address split put `s_modRom` and every
`g_MODromcart` staging buffer in emulated cart space. A v2 import with no
content rows (`packed 0 bytes from 0 files, 0 sidecar rows`) leaves the
raw-row and sidecar-row write sites - and the `g_Textures` band writes -
UNEXECUTED on every platform, so the arm64 pointer-translation question was
never actually tested. This tool manufactures the missing content rows from a
real base cart so the runtime paths run for real on Windows first (and later
on arm64 macOS).

rommod serves both row classes by REPLACING the compiled-slot pointer:
`file_resource_table[t].hw_address = portN64ToHost(s_romBase + row.off)` (raw)
and the same pattern onto the sidecar image (sidecar). So a fixture has to
prove two different things, and no single profile does both:

  --profile cutmap   rows >= 1 of each class, content nothing playable loads.
                     Proves the importer packs them and rommod runs both
                     portN64ToHost() row-application sites.
  --profile loaded   a row whose file a gate level really loads, so the
                     repointed address is DEREFERENCED by the level loader
                     (a cut-map row is computed and never read).

cutmap targets (unreachable content, so the change cannot affect any level):

  bg/bg_cat_all_p.seg  compiled index 21, pccg sidecar class -> "sidecars" row
                       Citadel is cut from the shipped game (bg.c maps
                       LEVELID_CITADEL to this bg; nothing else names it).
  LcatE                compiled index 650, raw class -> a "files" row
                       Citadel's per-region level file in the US table (a 7 B
                       empty-RZ stub in the vanilla cart). Citadel cannot be
                       selected, so nothing ever decompresses it.

loaded target (a level the gate plays):

  bg/bg_dam_all_p.seg  compiled index 14, pccg sidecar class -> "sidecars" row
                       Dam is in the golden set, so this is the profile meant to
                       dereference the repointed address. Measured at the pinned
                       golden seed (frames 1..400): flipping 16 B before the file
                       end left the D583 ROOMSET / D578 REACH statistics
                       byte-identical to the unmodded run - that byte is in a
                       region those frames never consult, so this profile is a
                       STUB: it proves the row is packed and applied, not that
                       anything read it.

DEREFERENCE-GRADE PROFILE -- `--profile deref` (D1141 design):

  Instead of flipping a byte (which the loader can ignore), re-encode a
  raw-class RZ file so the game MUST consume the mod's copy to work at all:

  LtitleE   compiled index 720, raw class -> a "files" row (the stage/menu text
            bank; src/game/language.c langInit() loads it with
            _fileNameLoadToBank(..., FILELOADMETHOD_DEFAULT, ...) on every boot,
            so a -level_33 run definitely loads AND inflates it). Overridable
            with --target; the target must be raw class (models, bg/*, stan/*,
            Tbg*, Usetup*, Ump_setup* are sidecar/setup class and refused).

  The tool re-deflates the file's decompressed bytes with a different zlib
  setting so the DECODED bytes are byte-identical to vanilla (so gameplay is
  unchanged and nothing may legitimately differ) while the ENCODED stream is
  different throughout and strictly SHORTER, and still fits inside the file's
  original C1 byte range (the raw counter-delta to the next row; a longer
  stream would read the next file's bytes and is refused). The freed bytes are
  zero-padded in place so no other file moves, and modtable's RZ-refine then
  reports the mod's row size as the new, smaller stream length - which is what
  reaches the manifest and then `resource_lookup_data_array[t].rom_size`.

  Why that is dereference-grade: ob.c load_resource() DMAs `rom_size` bytes
  from `file_resource_table[t].hw_address` to the end of the caller's buffer
  and inflates in place. With the row repointed, the game inflates the MOD's
  stream (a byte sequence that exists nowhere in the base cart) and gets the
  vanilla bytes back - the only way that can happen is by reading the mod copy
  through the translated pointer. The competing hypothesis (hw_address left on
  the vanilla cart bytes while rom_size is the mod's) is provably loud: the
  tool measures it offline and prints it - inflating vanilla's stream cut to
  the new size ends EARLY (Z_DATA_ERROR / truncated, never Z_STREAM_END),
  which is exactly what port/src/rzdecomp.c logs as "a mod file's compressed
  stream is corrupt or truncated". A clean run therefore shows the read.

Targets are looked up by COMPILED name: the .inc.c table is parsed with its
region #ifdef guards applied (the same parser modprepare uses), the name's
compiled index is its counter, and the base cart's C1 row with that counter is
the byte range. The C1 rows are NOT in compiled order, so a naive positional
join mislabels them - counter 650 is Citadel's file, not the row sitting at
position 650.

Both flips are one byte, placed in the file's DATA region (never in the bg
header, whose self-relative offset words the pccg converter parses). bg/*.seg
is uncompressed on ROM; a byte flip in an RZ stream would break decompression,
so the tool checks the stream magic and only allows compressed targets for
content nothing can load.

Nothing here is a distributable mod: it exists to exercise importer + runtime
code paths. It writes only under --out (required; there is no default so a
fixture can never land in the user's data/mods by accident).

Usage:
  python tools_pc/modfixture.py --out <mods-dir> [--profile cutmap|loaded|deref]
                                [--region ntsc-final] [--name d1139fx]
                                [--target NAME] [--base <cart>] [--keep-rom]
Then run the game with that mods dir on the executable's own directory
($E/mods) and look for the rommod report lines:
  "mod '<name>': packed <N> bytes from <n> files" plus the raw/sidecar row
counts in .import/mod.json.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import modtable  # noqa: E402  (tools_pc/modtable.py)

# profile -> (sidecar-class target, raw-class target, bytes to skip from the
# file tail). A raw target of None means that profile emits no raw row.
PROFILES = {
    "cutmap": (("bg/bg_cat_all_p.seg", 8), ("LcatE", 1)),
    "loaded": (("bg/bg_dam_all_p.seg", 16), None),
    # deref: no flip, no sidecar row - one re-encoded raw row (see DEREF_TARGET)
    "deref": (None, None),
}
# The deref profile's default target and the names that are NOT raw class
# (modprepare serves those as converted sidecars instead - D984).
DEREF_TARGET = "LtitleE"
SIDECAR_NAME_PREFIXES = ("bg/", "stan/", "Tbg", "Usetup", "Ump_setup")
TABLE_INC = os.path.join("assets", "obseg", "file_resource_table.inc.c")
REGION_COND = {"VERSION_US": "us", "VERSION_EU": "eu", "VERSION_JP": "jp",
               "LANG_US": "us", "LANG_EU": "eu", "LANG_JP": "jp"}
REGION_REFRESH = {"REFRESH_NTSC": "us", "REFRESH_PAL": "eu"}
RZ_MAGIC = b"\x11\x72"


def is_sidecar_class_name(name):
    """modprepare's class rule, mirrored: models (C*/G*/P*Z, not *_stanZ) and
    the pccg/setup families never reach the PC loaders as raw N64 bytes."""
    if name.startswith(SIDECAR_NAME_PREFIXES):
        return True
    return bool(name) and name[0] in "CGP" and name.endswith("Z") \
        and "_stan" not in name


def rz_decode(rom, off, size):
    """(decompressed bytes, exact stream length) for the RZ file at rom[off],
    or None when the byte range is not one complete stream. The stream length
    counts the 2-byte header; anything the inflate left unconsumed is padding
    that belongs to the row's byte range but not to the file."""
    if size < 3 or bytes(rom[off:off + 2]) != RZ_MAGIC:
        return None
    d = zlib.decompressobj(-15)
    try:
        data = d.decompress(bytes(rom[off + 2:off + size]))
        data += d.flush()
    except zlib.error:
        return None
    if not d.eof:
        return None
    return data, size - len(d.unused_data)


def rz_reencode_shorter(data, max_stream):
    """Re-encode `data` as an RZ stream that is (a) byte-identical when
    inflated, (b) strictly shorter than max_stream, (c) not byte-equal to
    vanilla's encoding. Returns (description, stream) for the shortest hit,
    or None if no shorter encoding exists (some vanilla files are already
    tight at every level - LdamE is one)."""
    best = None
    for lvl in range(1, 10):
        for mem in (8, 9):
            for strat in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED,
                          zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE, zlib.Z_FIXED):
                c = zlib.compressobj(lvl, zlib.DEFLATED, -15, mem, strat)
                stream = RZ_MAGIC + c.compress(data) + c.flush()
                d = zlib.decompressobj(-15)
                if d.decompress(stream[2:]) + d.flush() != data:
                    continue      # cannot happen for real deflate; never ship it
                if len(stream) < max_stream and \
                        (best is None or len(stream) < len(best[1])):
                    best = (f"deflate L{lvl}/memLevel {mem}/strategy {strat}",
                            stream)
    return best


def rz_truncate_reading(van_stream, new_size):
    """Offline measurement of the counterfactual the deref run rules out: what
    the game's inflate would produce if it read the VANILLA bytes at the mod's
    smaller rom_size. Returns (bytes_produced, eof, error)."""
    d = zlib.decompressobj(-15)
    err = ""
    try:
        out = d.decompress(van_stream[2:new_size]) + d.flush()
    except zlib.error as e:
        out, err = b"", str(e)
    return len(out), d.eof, err


def compiled_names(inc, region):
    """table_index -> filename for this region, honouring the table's region
    #ifdef guards (mirrors tools_pc/modprepare.py; region-guarded gaps shift
    every later index)."""
    cond = dict(REGION_COND)
    cond.update({k + "M": v for k, v in REGION_COND.items()})
    cond.update(REGION_REFRESH)
    want = {"ntsc-final": "us", "pal-final": "eu", "jpn-final": "jp"}[region]
    stack, rows = [], []
    rx = re.compile(r'\{\s*(\w+)\s*,\s*"([^"]*)"\s*,\s*(?:&(\w+)|0)\s*\}')
    for line in open(inc, encoding="latin-1"):
        m = re.match(r"^\s*#ifdef\s+(\w+)", line)
        if m:
            stack.append(m.group(1))
            continue
        if re.match(r"^\s*#endif\b", line):
            if stack:
                stack.pop()
            continue
        if not all(cond.get(c, "?") == want for c in stack):
            continue
        m = rx.search(line)
        if m:
            rows.append(m.group(2))
    return rows


def flip(data, off, size, tail_skip):
    """Flip one byte in the file's data region; returns the absolute offset.

    tail_skip bytes are skipped from the very end (the last bytes of a region
    are more likely to be a terminator than payload)."""
    pos = off + max(0, size - 1 - tail_skip)
    if pos >= len(data):
        raise SystemExit(f"fixture: target range 0x{pos:X} past the cart "
                         f"({len(data)} B)")
    data[pos] ^= 0x01
    return pos


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", required=True,
                    help="mods directory to build the fixture under "
                         "(required: never defaults into data/mods)")
    ap.add_argument("--region", default="ntsc-final")
    ap.add_argument("--name", default="d1139fx")
    ap.add_argument("--profile", choices=sorted(PROFILES), default="cutmap",
                    help="cutmap: both row classes, unreachable content "
                         "(import + pointer-application coverage). loaded: one "
                         "sidecar row on a level the gate plays, so the "
                         "repointed hw_address is dereferenced. deref: one raw "
                         "row whose RZ stream is re-encoded - same decoded "
                         "bytes, different and shorter encoding - so the level "
                         "load must inflate the mod's copy or fail loudly.")
    ap.add_argument("--target", help="deref profile: raw-class RZ target name "
                                     f"(default {DEREF_TARGET}, loaded by "
                                     "langInit() on every boot)")
    ap.add_argument("--base", help="base cart (default "
                                   "data/ge007.<region>.z64)")
    ap.add_argument("--keep-rom", action="store_true",
                    help="keep the modified cart copy next to --out instead "
                         "of a temp dir (it is a full cart: never ship it)")
    ap.add_argument("--keep-tmp", action="store_true",
                    help="pass --keep-tmp to modprepare (keep the converter "
                         "work directory)")
    a = ap.parse_args()

    base = a.base or os.path.join(REPO, "data", f"ge007.{a.region}.z64")
    if not os.path.isfile(base):
        raise SystemExit(f"fixture: base cart not found: {base}")
    out = os.path.abspath(a.out)
    inc = os.path.join(REPO, TABLE_INC)
    if not os.path.isfile(inc):
        raise SystemExit(f"fixture: name table not found: {inc}")

    rom = bytearray(modtable.load(base))
    files, meta = modtable.extract_table(rom, romnames=False)
    if files is None:
        raise SystemExit("fixture: base cart C1 file table not found")
    us = compiled_names(inc, a.region)
    by_ctr = {f["counter"]: f for f in files}

    print(f"base cart: {os.path.basename(base)} "
          f"sha1={hashlib.sha1(bytes(rom)).hexdigest()[:12]} "
          f"({len(rom):,} B, {meta['rows']} C1 rows, {len(us)} compiled rows)")

    deref = None          # (name, idx, vanilla stream len, new size, decompressed)
    if a.profile == "deref":
        target = a.target or DEREF_TARGET
        if target not in us or us.index(target) <= 0:
            raise SystemExit(f"fixture: deref target {target!r} is not in the "
                             f"{a.region} compiled table")
        idx = us.index(target)
        if is_sidecar_class_name(target):
            raise SystemExit(f"fixture: deref target {target!r} is sidecar/setup "
                             f"class; rommod serves it as a converted sidecar, "
                             f"never as a raw row (D984)")
        r = by_ctr.get(idx)
        if r is None or r.get("size", 0) < 8:
            raise SystemExit(f"fixture: compiled index {idx} ({target!r}) has "
                             f"no usable C1 row in the base cart")
        decoded = rz_decode(rom, r["off"], r["size"])
        if decoded is None:
            raise SystemExit(f"fixture: deref target {target!r} (C1 row at "
                             f"0x{r['off']:X}) is not a complete RZ stream; the "
                             f"deref profile needs a compressed raw-class file")
        dec, van_stream = decoded
        nxt = by_ctr.get(idx + 1)
        delta = (nxt["off"] - r["off"]) if nxt else len(rom) - r["off"]
        got = rz_reencode_shorter(dec, van_stream)
        if got is None:
            raise SystemExit(f"fixture: {target!r} has no shorter re-encoding "
                             f"(vanilla is already tight at {van_stream} B); "
                             f"pick another raw-class RZ target")
        how, newstream = got
        van_bytes = bytes(rom[r["off"]:r["off"] + van_stream])
        # Asserts BEFORE writing anything: identical decode, different encoded
        # bytes, and the stream fits the file's original C1 byte range so no
        # later file's bytes are ever read into it.
        chk = rz_decode(bytearray(newstream) + bytes(delta - len(newstream)),
                        0, delta)
        assert chk is not None and chk[0] == dec and chk[1] == len(newstream)
        assert newstream != van_bytes[:len(newstream)]
        if len(newstream) >= van_stream or len(newstream) > delta:
            raise SystemExit(f"fixture: re-encoded {target!r} is "
                             f"{len(newstream)} B; must be < the vanilla stream "
                             f"{van_stream} B and fit the C1 range {delta} B")
        # The dereference half rests on this measurement: reading vanilla's
        # bytes at the mod's smaller rom_size cannot reproduce the bank.
        produced, eof, zerr = rz_truncate_reading(van_bytes, len(newstream))
        if eof and produced == len(dec):
            print(f"fixture: deref target {target!r} is not dereference-grade "
                  f"(reading vanilla's bytes at the new {len(newstream)} B "
                  f"still yields the complete {produced} B decode, so a stale "
                  f"pointer would go unnoticed); pick a target whose stream "
                  f"ends inside the new size")
            return 1
        rom[r["off"]:r["off"] + delta] = \
            newstream + bytes(delta - len(newstream))
        deref = (target, idx, van_stream, len(newstream), len(dec), delta, how)
        print(f"  deref raw target {target!r} (compiled index {idx}): {how}")
        print(f"    vanilla stream {van_stream} B -> decoded {len(dec)} B "
              f"(identical); mod stream {len(newstream)} B "
              f"({van_stream - len(newstream)} B shorter); C1 byte range "
              f"{delta} B; encoded bytes differ throughout: yes")
        print(f"    counterfactual (hw_address left on the vanilla bytes at "
              f"the new rom_size {len(newstream)}): inflate gives "
              f"{produced} of {len(dec)} B, stream end: "
              f"{'reached' if eof else 'NOT reached (truncated)'}"
              + (f", zlib: {zerr}" if zerr else ""))

    side_t, raw_t = PROFILES[a.profile]
    plan = []
    for label, spec in (("sidecar", side_t), ("raw", raw_t)):
        if spec is None:
            continue
        target, skip = spec
        idx = us.index(target) if target in us else None
        if idx is None or idx <= 0:
            raise SystemExit(f"fixture: target {target!r} is not in the "
                             f"{a.region} compiled table")
        r = by_ctr.get(idx)
        if r is None or r.get("size", 0) < 4:
            raise SystemExit(f"fixture: compiled index {idx} ({target!r}) has "
                             f"no usable C1 row in the base cart")
        head = bytes(rom[r["off"]:r["off"] + 2])
        compressed = head == RZ_MAGIC
        if compressed and a.profile != "cutmap":
            raise SystemExit(f"fixture: {target!r} is an RZ stream; flipping a "
                             f"byte in it tests decompression failure, not the "
                             f"row write. Only the unreachable-content profile "
                             f"may target one.")
        pos = flip(rom, r["off"], r["size"], skip)
        plan.append((label, target, idx, r["size"], pos))
        print(f"  {label:>7} target {target!r} (compiled index {idx}, "
              f"C1 range 0x{r['off']:X} {r['size']} B"
              f"{', RZ stream' if compressed else ''}): "
              f"flip byte at cart 0x{pos:X}")

    tmp = tempfile.mkdtemp(prefix="modfixture-")
    try:
        modrom_path = os.path.join(tmp, f"{a.name}.z64")
        if a.keep_rom:
            modrom_path = os.path.join(out, f"{a.name}.modrom.z64")
            os.makedirs(out, exist_ok=True)
        with open(modrom_path, "wb") as f:
            f.write(rom)

        cmd = [sys.executable, os.path.join(HERE, "modprepare.py"),
               "--name", a.name, "--rom", modrom_path,
               "--region", a.region, "--out", out, "--tree", REPO]
        if a.keep_tmp:
            cmd.append("--keep-tmp")
        r = subprocess.run(cmd)
        if r.returncode != 0:
            raise SystemExit(f"fixture: modprepare failed "
                             f"(exit {r.returncode})")

        mj = os.path.join(out, a.name, ".import", "mod.json")
        man = json.load(open(mj))
        n_files, n_side = len(man.get("files", [])), len(man.get("sidecars", []))
        packed = sum(x.get("size", 0) for x in man.get("files", [])) + \
                 sum(x.get("size", 0) for x in man.get("sidecars", []))
        print(f"\nfixture built: {os.path.join(out, a.name)}")
        print(f"  manifest rows: files(raw) {n_files}  sidecars {n_side}  "
              f"textures {'yes' if man.get('textures') else 'no'}")
        print(f"  packed content: {packed:,} B")
        for x in man.get("files", []):
            print(f"    raw     counter {x['counter']} table_index "
                  f"{x['table_index']} {x['file']} ({x['size']} B)")
        for x in man.get("sidecars", []):
            print(f"    sidecar counter {x['counter']} table_index "
                  f"{x['table_index']} offset {x['offset']} size {x['size']}"
                  + (f" ns={x['ns']} nt={x['nt']}" if "ns" in x else ""))
        if a.profile == "deref":
            tgt, tidx, van, newsize, dsize, delta, how = deref
            rows = man.get("files", [])
            row = rows[0] if len(rows) == 1 else None
            row_name = os.path.basename(str(row.get("file", ""))) if row else ""
            if row is None or n_side != 0 or row_name != tgt \
                    or int(row.get("size", -1)) != newsize:
                print(f"fixture: TARGET NOT MET for profile deref - expected 1 "
                      f"raw row {tgt!r} of {newsize} B and 0 sidecar rows; got "
                      f"{len(rows)} raw / {n_side} sidecar")
                return 1
            print(f"  deref row produced: counter {row['counter']} table_index "
                  f"{row['table_index']} file {row['file']} size {row['size']} "
                  f"(compiled index {tidx}; vanilla {van} B -> mod {newsize} B, "
                  f"decompressed {dsize} B unchanged)")
            print(f"fixture: sidecar rows {n_side}, raw rows {n_files} "
                  f"(profile deref target met)")
            print(f"  mods dir for the run: {out}  (mod name: {a.name})")
            return 0
        want_raw = a.profile == "cutmap"
        if n_side < 1 or (want_raw and n_files < 1):
            want = ("both a raw and a sidecar row" if want_raw
                    else "at least one sidecar row")
            print(f"fixture: TARGET NOT MET for profile {a.profile} - "
                  f"expected {want}")
            return 1
        print(f"fixture: sidecar rows {n_side}, raw rows {n_files} "
              f"(profile {a.profile} target met)")
        print(f"  mods dir for the run: {out}  (mod name: {a.name})")
        return 0
    finally:
        if not a.keep_rom and not a.keep_tmp:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
