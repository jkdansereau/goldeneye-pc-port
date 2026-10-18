#!/usr/bin/env python3
"""modprepare — prepare a drop-in GE mod for the PC port (mod-loader M1).

Turns a console mod (xdelta/BPS/IPS patch or a full .z64) into the runtime
package consumed by port/src/rommod.c:

    data/mods/<name>/
        files/<NAME>       one raw file per manifest "files" row (the mod ROM
                           is only a backing store; it is never written)
        segs/textures.bin  the g_Textures images band (only when the mod
                           re-packs g_Textures), the runtime's copy range:
                           band_size + 0x20 slack, clamped at the ROM end
        .import/mod.json   manifest (base stamp, raw-file rows, sidecar rows)
        .import/modside.bin  PC-layout sidecar image for changed sidecar-class
                           files (pcmodels/pccg converters), 16-aligned
        IMPORT.txt         human-readable import stamp (importer, base ROM,
                           region, source, counts)

Pipeline (C3' design, docs/dev/notes/MOD-LOADER-C3-REVIEW.md):
  P1  materialize the mod ROM (tools_pc/modpatch/modpatch.exe — byte-verified
      vs xdelta3; or copy a full .z64)
  P2  C1 file tables for base + mod (modtable.py: RZ-marker scan, no
      hardcoded offsets; RZ sizes refined to true stream end so repacked
      alignment padding is not misread as file data)
  P3  per-counter diff + class assignment:
        - pcmodels class (C*/G*/P*Z models) and pccg class (bg/*.seg,
          Tbg_*_stanZ, Usetup*Z) are re-converted from the MOD's N64 bytes by
          d43/d69/d88 emit runs pointed at the mod ROM + C1 filelist; a file
          becomes a sidecar row iff its converted image differs from the
          base conversion (same local zlib on both sides, so the diff is
          meaningful)
        - every other changed counter is served raw from the mod ROM copy
      The base conversions are regenerated with the same interpreter/zlib as
      the mod's (NOT compared against the committed data/pcmodels-*, which a
      different zlib version may compress differently).
  P4  per-file layout: raw files -> files/<NAME>, texture band ->
      segs/textures.bin, sidecar image -> .import/modside.bin, manifest
      -> .import/mod.json, stamp -> IMPORT.txt (no mod ROM image)
  P5  summary (changed counts per class, capacity warnings from d43)

Vanilla gate: this tool only writes under --out (default data/mods/) and a
temp dir; the committed baseline is never touched.

usage:
  modprepare.py --name NAME (--patch PATCH.xdelta | --rom MOD.z64)
                [--base BASE.z64] [--region ntsc-final] [--out DIR]
                [--keep-tmp] [--quiet]
"""
import argparse
import csv
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)

# Bump whenever the import output's format or meaning changes: the runtime
# (port/src/rommod.c ROMMOD_IMPORTER_VERSION) checks it and a bump forces
# every installed mod to be re-imported. v1 = manifests without a compat
# stamp (base_rom_sha1 / region / importer_version). v2 = the whole-ROM
# layout (modrom.z64). v3 = the per-file layout (files/ + segs/ + .import/,
# no mod ROM image is written).
IMPORTER_VERSION = 3


def run(cmd, **kw):
    print(f"  $ {' '.join(str(c) for c in cmd)}")
    return subprocess.run([str(c) for c in cmd], cwd=REPO, **kw)


def load(p):
    with open(p, "rb") as f:
        return f.read()


def table_names():
    """counter -> filename from file_resource_table.inc.c (row 0 = NULLFILE)."""
    names, row = {}, 0
    pat = re.compile(r'\{\s*\w+\s*,\s*"([^"]*)"')
    with open(os.path.join(REPO, "assets/obseg/file_resource_table.inc.c"),
              encoding="latin-1") as f:
        for line in f:
            m = pat.search(line)
            if not m:
                continue
            names[row] = m.group(1)
            row += 1
    return names


def is_model_name(n):
    return bool(n) and n[0] in "CGP" and n.endswith("Z") and "_stan" not in n


def read_manifest(path):
    """manifest.csv (name,offset,size) -> {name: (offset, size)}."""
    out = {}
    with open(path, newline="") as f:
        for r in csv.reader(f):
            if len(r) >= 3 and r[0] != "name":
                out[r[0]] = (int(r[1]), int(r[2]))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--name", required=True, help="mod dir name under --out")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--patch", help="console ROM patch (xdelta/vcdiff/bps/ips)")
    g.add_argument("--rom", help="full mod .z64 (copied as-is)")
    ap.add_argument("--base", help="base ROM (default data/ge007.<region>.z64)")
    ap.add_argument("--region", default="ntsc-final")
    ap.add_argument("--out", default=os.path.join(REPO, "data", "mods"))
    ap.add_argument("--keep-tmp", action="store_true")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args(argv)

    base = a.base or os.path.join(REPO, f"data/ge007.{a.region}.z64")
    if not os.path.exists(base):
        print(f"base ROM not found: {base}", file=sys.stderr)
        return 2
    base_rom = load(base)
    if base_rom[:4] != b"\x80\x37\x12\x40":
        print(f"{base}: bad N64 magic", file=sys.stderr)
        return 2

    tmp = tempfile.mkdtemp(prefix="modprepare-")
    try:
        # ------------------------------------------------------------ P1 ---
        print(f"[P1] materialize mod ROM -> {tmp}/modrom.z64")
        if a.patch:
            mp = os.path.join(HERE, "modpatch", "modpatch.exe")
            r = run([mp, base, a.patch, os.path.join(tmp, "modrom.z64")])
            if r.returncode != 0:
                print("modpatch failed", file=sys.stderr)
                return 1
        else:
            shutil.copyfile(a.rom, os.path.join(tmp, "modrom.z64"))
        mod_rom = load(os.path.join(tmp, "modrom.z64"))
        if mod_rom[:4] != b"\x80\x37\x12\x40":
            print("materialized ROM: bad N64 magic", file=sys.stderr)
            return 1
        print(f"  base {len(base_rom):,} B -> mod {len(mod_rom):,} B")

        # ------------------------------------------------------------ P2 ---
        print("[P2] C1 file tables (modtable.py)")
        inc = os.path.join(REPO, "assets/obseg/file_resource_table.inc.c")
        for tag, rom in (("base", base), ("mod", os.path.join(tmp, "modrom.z64"))):
            r = run([sys.executable, os.path.join(HERE, "modtable.py"), rom,
                     "--names", inc, "--romnames",
                     "--json", os.path.join(tmp, f"{tag}_table.json"),
                     "--filelist-csv", os.path.join(tmp, f"{tag}_filelist.csv")])
            if r.returncode != 0:
                print(f"modtable failed for {tag}", file=sys.stderr)
                return 1
        base_tbl = json.load(open(os.path.join(tmp, "base_table.json")))["files"]
        mod_tbl = json.load(open(os.path.join(tmp, "mod_table.json")))["files"]
        if len(base_tbl) != len(mod_tbl):
            print(f"WARNING: table row count differs "
                  f"({len(base_tbl)} base vs {len(mod_tbl)} mod); extra mod "
                  f"rows beyond the vanilla table are ignored at runtime")

        names = table_names()

        # Compiled-table position map (D410): a C1 row index is NOT the
        # file_resource_table[] slot — the compiled per-region table skips
        # NULLFILE and region-excluded rows, so runtime patches must carry the
        # compiled position. gen_romassets resolves the exact compiled order
        # with vanilla ROM offsets; join on offset.
        REGION_SHORT = {"ntsc-final": "u", "pal-final": "e",
                        "jpn-final": "j"}
        rshort = REGION_SHORT[a.region]
        sys.path.insert(0, os.path.join(REPO, "scripts"))
        from gen_romassets import Csv, parse_resource_table, resolve_obseg
        # D410: the compiled table is file_resource_table.inc.c verbatim
        # (region-filtered, NO dedup — gen_romassets' parse_resource_table
        # dedups by target symbol, which drops real rows like BG_LUE_ALL_P
        # that share &bg_imp_all_p_seg with an earlier row). Parse it raw.
        _cr = {"VERSION_US": "u", "VERSION_EU": "e", "VERSION_JP": "j"}
        _rr = rshort
        # NOTE: the first compiled row is `{NULLFILE, "", 0}` — no &target.
        # It must occupy index 0 or every table_index comes out off by one
        # (D410b: models/text patched into the wrong slot).
        _rxrow = re.compile(
            r'\{\s*(\w+)\s*,\s*"([^"]*)"\s*,\s*(?:&(\w+)|0)\s*\}')
        _stack, us_rows = [], []
        for line in open(os.path.join(REPO, "assets/obseg/file_resource_table.inc.c"),
                         encoding="latin-1"):
            m = re.match(r"^\s*#ifdef\s+(\w+)", line)
            if m:
                _stack.append(m.group(1)); continue
            if re.match(r"^\s*#endif\b", line):
                if _stack: _stack.pop()
                continue
            if not all(_cr.get(c, "?") == _rr for c in _stack):
                continue
            m = _rxrow.search(line)
            if m:
                us_rows.append((m.group(1), m.group(2)))
        def _norm(n):
            for e in (".seg", ".bin"):
                if n.endswith(e):
                    n = n[:-len(e)]
            return n.rsplit("/", 1)[-1]
        name2pos = {}
        for t, (sym, p) in enumerate(us_rows):
            for key in (_norm(p), sym, sym[:-4] if sym.endswith("_seg") else None):
                if key:
                    name2pos.setdefault(key, t)
        # offset join: rows resolve through the region CSV with the exact
        # candidate logic of gen_romassets.resolve_obseg (path candidates
        # first, then symbol fallback). The CSV lists EMPTY slots too, and an
        # empty slot shares its offset with the next file — so a non-empty
        # hit must win over a size-0 one at the same offset (two passes).
        csvmap = Csv(rshort)
        def _resolve(t):
            sym, p = us_rows[t]
            base = p.rsplit("/", 1)[-1]
            hit = csvmap.lookup(Csv.name_candidates(base))
            if hit is None:
                cands = Csv.name_candidates(sym)
                if sym.endswith("_seg"):
                    cands += Csv.name_candidates(sym[:-4])
                hit = csvmap.lookup(cands)
            return hit
        off2pos = {}
        for t in range(len(us_rows)):          # non-empty hits first
            hit = _resolve(t)
            if hit and hit[1] > 0:
                off2pos.setdefault(hit[0], t)
        for t in range(len(us_rows)):          # then empty-slot fill
            hit = _resolve(t)
            if hit and hit[1] == 0:
                off2pos.setdefault(hit[0], t)
        # Name-based slot mapping (D410c): MOD tooling may reorder/rename C1
        # rows, so positional counter identity does NOT hold (GF64: only
        # 240/727 rows keep their vanilla name at the same counter). The ROM's
        # own name pool is the ground truth for row identity; the compiled
        # slot comes from this build's region-filtered inc.c (name2pos).
        def slot_for_name(name):
            if not name:
                return None
            for key in (_norm(name), name,
                        name[:-4] if name.endswith((".seg", ".bin")) else None):
                if key and key in name2pos:
                    return name2pos[key]
            return None

        # Counter-identity maps (D412): a working console mod keeps counter N
        # holding file N's (possibly remade) content — the game indexes
        # file_resource_table[] by counter. The ROM name pool is NOT reliable
        # row identity (GF64's pool is ordered differently from its counters;
        # see modtable.emit_filelist_csv). All base/mod joins are positional.
        base_by_ctr = {f["counter"]: f for f in base_tbl}

        # ------------------------------------------------------------ P3 ---
        print("[P3] convert + diff (d43/d69/d88 on base and mod)")
        d43, d69, d88 = (os.path.join(HERE, s) for s in
                         ("d43_emit.py", "d69_emit.py", "d88_emit.py"))
        # base: strict (any failure means our reference is broken)
        for script, outdir in ((d43, "van-pcmodels"), (d69, "van-pccg")):
            r = run([sys.executable, script, a.region,
                     "--out", os.path.join(tmp, outdir)])
            if r.returncode != 0:
                print(f"base conversion failed: {script}", file=sys.stderr)
                return 1
        r = run([sys.executable, d88, a.region, "--out",
                 os.path.join(tmp, "van-pccg")])
        if r.returncode != 0:
            print("base conversion failed: d88", file=sys.stderr)
            return 1
        # Mod item table (modprops.py): its MODELFILEHEADER counts drive the
        # mod-side d43 run, so renamed/new prop models (not in the vanilla
        # header set) get converted too.
        import modprops
        model_tables = modprops.extract(base_rom, mod_rom)  # props + chrs
        extra_csv = os.path.join(tmp, "mod_models.csv")
        with open(extra_csv, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["name", "ns", "nt"])
            for key in ("props", "chrs"):
                t = model_tables[key]
                for r in (t["rows"] if t else []):
                    w.writerow([r["name"], r["ns"], r["nt"]])
        # mod: --soft (capacity overflows are reported, not fatal)
        mfl = os.path.join(tmp, "mod_filelist.csv")
        for script, outdir, extra in (
                (d43, "mod-pcmodels", ["--soft", "--extra-models", extra_csv]),
                (d69, "mod-pccg", []),
                (d88, "mod-pccg", [])):
            r = run([sys.executable, script, a.region,
                     "--rom", os.path.join(tmp, "modrom.z64"),
                     "--filelist", mfl,
                     "--out", os.path.join(tmp, outdir)] + extra)
            if r.returncode != 0:
                print(f"mod conversion failed: {script}", file=sys.stderr)
                return 1

        def diff_sidecar_class(van_img, mod_img, van_man, mod_man, counters):
            """changed sidecar-class files -> [(counter, name, off, size)];
            images are loaded bytes, manifests {name: (off, size)} keyed by
            the SAME names on both sides (counters maps name->counter)."""
            out = []
            for name, (vo, vs) in sorted(van_man.items()):
                ctr = counters.get(name)
                if ctr is None:
                    continue
                mv = mod_man.get(name)
                if mv is None:
                    continue  # present in base, absent in mod: nothing to serve
                mo, ms = mv
                if mod_img[mo:mo + ms] == van_img[vo:vo + vs]:
                    continue
                out.append((ctr, name, mo, ms))
            # mod-only files (vanilla-empty slots the mod fills). Names that
            # exist in BOTH manifests are fully handled above — a file whose
            # images match was skipped there and must NOT be re-added here.
            for name, (mo, ms) in sorted(mod_man.items()):
                if name in van_man:
                    continue
                ctr = counters.get(name)
                if ctr is None:
                    continue
                out.append((ctr, name, mo, ms))
            return out

        # pcmodels class: names keyed by manifest name == table name
        van_pm = read_manifest(os.path.join(tmp, "van-pcmodels/manifest.csv"))
        mod_pm = read_manifest(os.path.join(tmp, "mod-pcmodels/manifest.csv"))
        # Effective (NS, NT) per mod-converted model (d43 headers.csv): the
        # layout counts of the emitted image. Carried into the manifest so
        # rommod can apply them to the compiled MODELFILEHEADER at runtime
        # (vanilla values are still what objecthandler_2.c would use).
        mod_hdr_nsnt = {}
        _hp = os.path.join(tmp, "mod-pcmodels/headers.csv")
        if os.path.exists(_hp):
            with open(_hp, newline="") as f:
                for r in csv.reader(f):
                    if len(r) >= 3 and r[0] != "name":
                        mod_hdr_nsnt[r[0]] = (int(r[1]), int(r[2]))
        van_pccg = read_manifest(os.path.join(tmp, "van-pccg/manifest.csv"))
        mod_pccg = read_manifest(os.path.join(tmp, "mod-pccg/manifest.csv"))

        # MOD-side name per row: the record's OWN filename pointer (romname).
        # The game resolves files by strcmp on that name (fileGetIndex), and
        # on GF64's 46 moved rows content follows the name 16:6 over the
        # position (measured 2026-09-28). Positional inc.c names only as a
        # fallback for rows whose name could not be read.
        mod_name_by_ctr = {f["counter"]: (f.get("romname")
                                          or names.get(f["counter"], "") or "")
                           for f in mod_tbl}
        base_by_name = {f["romname"]: f for f in base_tbl
                        if f.get("romname")}

        # Slot reuse for names the compiled table does not have: a mod built
        # with the Setup Editor keeps the row count and swaps names (GF64:
        # 441 new names <-> 441 dropped), so every new name can take over the
        # compiled slot of a vanilla name the mod no longer has. The runtime
        # rewrites that slot's filename (manifest "rename"); fileGetIndex()
        # then finds it by name. Model names prefer freed model slots.
        mod_names = {_norm(n) for n in mod_name_by_ctr.values() if n}
        free_model, free_other = [], []
        for t in range(1, len(us_rows)):
            vn = _norm(us_rows[t][1])
            if vn and vn not in mod_names:
                (free_model if is_model_name(vn) else free_other).append(t)
        alloc = {}

        def slot_or_alloc(name):
            """(table_index, renamed) — the compiled slot for `name`, or a
            freed slot it is renamed into; (None, False) if none is left."""
            ti = slot_for_name(name)
            if ti is not None:
                return ti, False
            if name in alloc:
                return alloc[name], True
            pool = free_model if is_model_name(name) else free_other
            pool = pool or free_other or free_model
            if not pool:
                return None, False
            alloc[name] = pool.pop(0)
            return alloc[name], True
        ctr_by_name = {}
        for ctr, rn in mod_name_by_ctr.items():
            if is_model_name(rn):
                ctr_by_name.setdefault(rn, ctr)
        pccg_names = set(van_pccg) | set(mod_pccg)
        pccg_ctr = {}
        for ctr, rn in mod_name_by_ctr.items():
            if rn in pccg_names:
                pccg_ctr.setdefault(rn, ctr)

        van_pm_img = load(os.path.join(tmp, "van-pcmodels/pcmodels.bin"))
        mod_pm_img = load(os.path.join(tmp, "mod-pcmodels/pcmodels.bin"))
        side_pm = diff_sidecar_class(van_pm_img, mod_pm_img,
                                     van_pm, mod_pm, ctr_by_name)

        van_cg_img = load(os.path.join(tmp, "van-pccg/pccg.bin"))
        mod_cg_img = load(os.path.join(tmp, "mod-pccg/pccg.bin"))
        side_cg = []
        for name in sorted(set(van_pccg) | set(mod_pccg)):
            ctr = pccg_ctr.get(name)
            if ctr is None:
                continue
            v = van_pccg.get(name)
            m = mod_pccg.get(name)
            if v and m:
                vb, mb = van_cg_img[v[0]:v[0] + v[1]], mod_cg_img[m[0]:m[0] + m[1]]
                if vb == mb:
                    continue
                side_cg.append((ctr, name, m[0], m[1]))
            elif m:
                side_cg.append((ctr, name, m[0], m[1]))

        # Setups are served from the mod: the item table is rebuilt from the
        # mod's own (manifest "props"), so the setups' prop IDs resolve.
        n_setup_side = 0

        # raw class: everything else that changed, served from the mod ROM.
        # Compare POSITIONALLY (counter N vs counter N — counter identity).
        sidecar_counters = {c for c, _, _, _ in side_pm} | \
                           {c for c, _, _, _ in side_cg}
        raw_rows = []
        n_same = 0
        n_modonly = 0
        n_setup_skip = 0
        for mf in mod_tbl:
            ctr = mf["counter"]
            if ctr == 0 or ctr in sidecar_counters:
                continue
            rn = mod_name_by_ctr.get(ctr, "")
            if mf["size"] == 0 or not rn:
                continue  # deleted/empty in the mod: nothing to serve
            bf = base_by_name.get(rn)
            vb = base_rom[bf["off"]:bf["off"] + bf["size"]] \
                if bf and bf["size"] else None
            mb = mod_rom[mf["off"]:mf["off"] + mf["size"]]
            if vb == mb:
                n_same += 1
                continue
            ti, renamed = slot_or_alloc(rn)
            if ti is None:
                print(f"  WARN: {rn} (mod ctr {ctr}): no free compiled-table "
                      f"slot left; row skipped")
                continue
            n_modonly += renamed
            raw_rows.append(dict({"counter": ctr, "off": mf["off"],
                                  "size": mf["size"],
                                  "table_index": ti,
                                  "name": rn},
                                 **({"rename": rn} if renamed else {})))

        print(f"  sidecar rows: pcmodels {len(side_pm)}, pccg {len(side_cg)} "
              f"(setup-served-from-base: {n_setup_side} sidecar, "
              f"{n_setup_skip} raw)")
        print(f"  raw rows:     {len(raw_rows)} (unchanged: {n_same}, "
              f"new names in reused slots: {n_modonly})")

        # ------------------------------------------------------------ P4 ---
        print("[P4] pack per-file layout (files/ + segs/ + .import/)")
        dest = os.path.join(a.out, a.name)
        import_dir = os.path.join(dest, ".import")
        # A v2 import left a root mod.json and a full modded-ROM copy
        # (modrom.z64, never to be distributed); drop both on re-import.
        for stale in ("mod.json", "modrom.z64", "modside.bin"):
            sp = os.path.join(dest, stale)
            if os.path.isfile(sp):
                os.remove(sp)
        os.makedirs(os.path.join(dest, "files"), exist_ok=True)
        os.makedirs(import_dir, exist_ok=True)
        chunks, sidecars, off = [], [], 0
        n_unmapped = 0
        pm_ctrs = {c for c, _, _, _ in side_pm}
        for ctr, name, o, s in sorted(side_pm + side_cg):
            ti, renamed = slot_or_alloc(name)
            if ti is None:
                n_unmapped += 1
                continue
            start = (off + 15) & ~15
            if start > off:
                chunks.append(b"\x00" * (start - off))
                off = start
            src = mod_pm_img if ctr in pm_ctrs else mod_cg_img
            chunks.append(src[o:o + s])
            row = {"counter": ctr, "offset": off, "size": s,
                   "table_index": ti, "name": name}
            if renamed:
                row["rename"] = name
            if ctr in pm_ctrs and name in mod_hdr_nsnt:
                row["ns"], row["nt"] = mod_hdr_nsnt[name]
            sidecars.append(row)
            off += s
        total = (off + 15) & ~15
        if off % 16:
            chunks.append(b"\x00" * (16 - off % 16))
        # Final guard: one patch per compiled slot. A collision means the
        # C1->table mapping is broken; a corrupted manifest is worse than a
        # loud failure.
        seen_ti = {}
        for r in raw_rows + sidecars:
            ti = r["table_index"]
            if ti in seen_ti:
                sys.exit(f"FATAL: table_index {ti} claimed by both counter "
                         f"{seen_ti[ti]} and counter {r['counter']}")
            seen_ti[ti] = r["counter"]
            # name := the slot actually patched (compiled-table path); C1
            # positional labels drift after region-guarded gaps.
            r["name"] = us_rows[ti][1]
        side_path = os.path.join(import_dir, "modside.bin")
        with open(side_path, "wb") as f:
            for c in chunks:
                f.write(c)

        # M1 per-file layout: one raw file per row (NAME = the row's rename
        # if present, else its compiled slot name), plus the texture band
        # when the mod re-packs g_Textures. The mod ROM image was only ever
        # a backing store for these byte ranges; it is not written any more.
        # Two rows claiming the same NAME cannot be served as one file.
        seen_names = set()
        for r in raw_rows:
            nm = r.get("rename") or r["name"]
            if nm in seen_names:
                sys.exit(f"FATAL: raw file name {nm!r} (counter {r['counter']}) "
                         f"would be written twice; the per-file layout "
                         f"cannot serve two rows as files/{nm}")
            seen_names.add(nm)
            d = os.path.join(dest, "files")
            if nm in ("", ".", "..") or any(ch in nm for ch in "/\\:"):
                sys.exit(f"FATAL: raw file name {nm!r} is not a plain name")
            with open(os.path.join(d, nm), "wb") as f:
                f.write(mod_rom[r["off"]:r["off"] + r["size"]])

        manifest = {
            "name": a.name,
            "base_rom_size": len(base_rom),
            "base_rom_sha1": hashlib.sha1(base_rom).hexdigest(),
            "region": a.region,
            "importer_version": IMPORTER_VERSION,
            "rom_size": len(mod_rom),   # the mod ROM size (informational)
            "files": [dict({"counter": r["counter"],
                            "file": f"files/{r.get('rename') or r['name']}",
                            "size": r["size"],
                            "table_index": r["table_index"]},
                           **({"rename": r["rename"]} if "rename" in r
                              else {}))
                      for r in raw_rows],
            "sidecars": [dict({"counter": r["counter"], "offset": r["offset"],
                               "size": r["size"],
                               "table_index": r["table_index"]},
                              **({"ns": r["ns"], "nt": r["nt"]}
                                 if "ns" in r else {}),
                              **({"rename": r["rename"]}
                                 if "rename" in r else {}))
                         for r in sidecars],
            "audio": {"redirects": []},
        }
        # Texture table (g_Textures + images band): mods may re-pack it
        # (GF64: 4-byte entries, 3915 textures, band moved). Absent = vanilla.
        import modtextures
        tex = modtextures.extract(base_rom, mod_rom, a.region)
        if tex:
            # band file = the runtime's copy range verbatim (band_size +
            # 0x20 DMA slack, clamped at the mod ROM end, exactly as
            # rommodLoadExtension clamps it), so the runtime packs the
            # file as-is. band_off/band_size stay in the manifest for the
            # record; the runtime ignores band_off.
            band_off, band_size = tex["band_off"], tex["band_size"]
            end = min(band_off + band_size + 0x20, len(mod_rom))
            os.makedirs(os.path.join(dest, "segs"), exist_ok=True)
            with open(os.path.join(dest, "segs", "textures.bin"), "wb") as f:
                f.write(mod_rom[band_off:end])
            tex["band_file"] = "segs/textures.bin"
            manifest["textures"] = tex
        # Model tables (modprops): the runtime rebuilds PitemZ_entries
        # ("props") and c_item_entries ("chrs") from them. (NS, NT) = the
        # counts d43 actually laid each sidecar out with (it may have
        # inferred them past a stale header), so header and image agree.
        for key, t in model_tables.items():
            if not t:
                continue
            for r in (t["rows"] if key in ("props", "chrs") else []):
                if r["name"] in mod_hdr_nsnt:
                    r["ns"], r["nt"] = mod_hdr_nsnt[r["name"]]
            manifest[key] = t   # props / chrs / levels
        # newline="\n": the runtime JSON parser stops on NUL and the manifest
        # reader does not normalise line endings; CRLF from a Windows default
        # text write bloats the file and (with the pre-D412 unterminated
        # buffer) made the EOF check read out of bounds.
        with open(os.path.join(import_dir, "mod.json"), "w", newline="\n") as f:
            json.dump(manifest, f, indent=1)
            f.write("\n")

        # IMPORT.txt: the human-readable import stamp, mod root (line 1 is
        # the importer version; the machine-readable manifest lives in
        # .import/mod.json).
        base_sha1 = hashlib.sha1(base_rom).hexdigest()
        with open(os.path.join(dest, "IMPORT.txt"), "w", newline="\n") as f:
            f.write(f"importer: {IMPORTER_VERSION}\n")
            f.write(f"base: {os.path.basename(base)}\n")
            f.write(f"base_sha1: {base_sha1}\n")
            f.write(f"region: {a.region}\n")
            f.write(f"source: {os.path.basename(a.patch or a.rom)}\n")
            f.write(f"files: {len(raw_rows)}\n")
            f.write(f"sidecars: {len(sidecars)}\n")
            f.write(f"textures: {'yes' if tex else 'no'}\n")

        # ------------------------------------------------------------ P5 ---
        print(f"[P5] wrote {dest}")
        print(f"  .import/mod.json: {len(raw_rows)} raw rows, "
              f"{len(sidecars)} sidecar rows; modside.bin {total:,} B; "
              f"{len(seen_names)} raw files; mod ROM {len(mod_rom):,} B "
              f"(not stored)")
        if not a.quiet:
            print("\n  changed sidecar-class files:")
            for ctr, name, o, s in sorted(side_pm + side_cg):
                print(f"    ctr={ctr:3d} {name}")
            if raw_rows:
                print("  changed raw-class files (first 24):")
                for r in raw_rows[:24]:
                    print(f"    ctr={r['counter']:3d} {r['name']} "
                          f"({r['size']:,} B)")
                if len(raw_rows) > 24:
                    print(f"    ... and {len(raw_rows) - 24} more")
        return 0
    finally:
        if a.keep_tmp:
            print(f"(temp kept: {tmp})")
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
