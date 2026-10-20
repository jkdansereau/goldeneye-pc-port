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
                [--tree DIR] [--keep-tmp] [--quiet]

A failed import (any failure after argument parsing) writes
<out>/<name>/IMPORT.txt with line 1 `importer: N` and an `error:` line, and
exits non-zero; a successful import keeps the normal stamp.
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
import traceback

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


# Module-level hook (frozen-bundle support, mod-loader M2): when set, helper
# scripts run through it instead of a subprocess -- the frozen converter has
# no user Python to spawn, so prepare-assets.py points this at run_emit():
#   SCRIPT_RUNNER(script_basename, args, cwd) -> exit code
SCRIPT_RUNNER = None


def _run_script(script_path, args, cwd=REPO):
    """Run one helper script, printing the `$ ...` command line.
    Default: a subprocess with cwd=tree (as before). When the SCRIPT_RUNNER
    hook is set it is called with (script basename, args, cwd) and its
    return value is the exit code."""
    args = [str(c) for c in args]
    if SCRIPT_RUNNER is None:
        cmd = [sys.executable, str(script_path), *args]
        print(f"  $ {' '.join(cmd)}")
        return subprocess.run(cmd, cwd=cwd).returncode
    print(f"  $ {os.path.basename(str(script_path))} {' '.join(args)}")
    return SCRIPT_RUNNER(os.path.basename(str(script_path)), args, cwd)


class _ImportFailed(Exception):
    """post-parse import failure (the dest IMPORT.txt carries the error)."""


def _write_failure(a, msg):
    """Failure stamp <out>/<name>/IMPORT.txt: line 1 the importer version,
    then a one-line `error:` (the loader records broken imports per mod)."""
    dest = os.path.join(a.out, a.name)
    try:
        os.makedirs(dest, exist_ok=True)
        with open(os.path.join(dest, "IMPORT.txt"), "w", newline="\n") as f:
            f.write(f"importer: {IMPORTER_VERSION}\n")
            f.write(f"error: {' '.join(str(msg).split())}\n")
    except OSError as e:
        print(f"modprepare: cannot write failure IMPORT.txt: {e}",
              file=sys.stderr)


def load(p):
    with open(p, "rb") as f:
        return f.read()


def table_names(inc_path):
    """counter -> filename from file_resource_table.inc.c (row 0 = NULLFILE)."""
    names, row = {}, 0
    pat = re.compile(r'\{\s*\w+\s*,\s*"([^"]*)"')
    with open(inc_path, encoding="latin-1") as f:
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


# --- M4 modconfig.txt (Dab-grammar data core: weapon / ammo) ---------------
# A mod-authored gameplay-config file. modprepare parses this Dab-grammar
# subset (the runtime rommod.c applies the emitted "modconfig" manifest section
# into the game's own tables — WeaponStats + ammo_related[].MaxAmmo). Field
# names stay in sync with rommod.c s_wcfgKeys. Dab tokenizer: whitespace-
# separated; ; # // comments to EOL; "quoted" strings; { } single-char tokens;
# ints base-0 (0x ok); floats base-10. An unknown top-level token is logged and
# its block skipped (a PD-only block in a shared file must not kill the GE part).

_WCFG_FIELDS = ("magSize", "autoFiringRate", "singleFiringRate",
                "objectsShootThrough", "destructionAmount", "inaccuracy",
                "zoom", "crosshairSpeed", "aimLockSpeed", "sway",
                "forceOfImpact", "ammoType")


# D994: symbolic ids. The ids in a modconfig.txt are raw enum values, and the
# two enums do NOT start where a mod author expects: ITEM_UNARMED is 0 (so the
# PP7 is 4, the SILENCED PP7 -- what you spawn holding on the Dam -- is 5), and
# AMMO_NONE is 0 (so 9mm is 1, rifle 3). A wrong id is silently applied to a
# different weapon/ammo type and the mod looks "not felt" in game. These tables
# are generated from src/bondconstants.h (regenerate with
# tools_pc/gen_modconfig_ids.py) so a modconfig may name ids symbolically
# ("weapon ITEM_WPPKSIL { magSize 3 }") and so the import echoes the resolved
# name of every numeric id.
_ITEM_IDS = {
    "ITEM_UNARMED": 0,
    "ITEM_FIST": 1,
    "ITEM_KNIFE": 2,
    "ITEM_THROWKNIFE": 3,
    "ITEM_WPPK": 4,
    "ITEM_WPPKSIL": 5,
    "ITEM_TT33": 6,
    "ITEM_SKORPION": 7,
    "ITEM_AK47": 8,
    "ITEM_UZI": 9,
    "ITEM_MP5K": 10,
    "ITEM_MP5KSIL": 11,
    "ITEM_SPECTRE": 12,
    "ITEM_M16": 13,
    "ITEM_FNP90": 14,
    "ITEM_SHOTGUN": 15,
    "ITEM_AUTOSHOT": 16,
    "ITEM_SNIPERRIFLE": 17,
    "ITEM_RUGER": 18,
    "ITEM_GOLDENGUN": 19,
    "ITEM_SILVERWPPK": 20,
    "ITEM_GOLDWPPK": 21,
    "ITEM_LASER": 22,
    "ITEM_WATCHLASER": 23,
    "ITEM_GRENADELAUNCH": 24,
    "ITEM_ROCKETLAUNCH": 25,
    "ITEM_GRENADE": 26,
    "ITEM_TIMEDMINE": 27,
    "ITEM_PROXIMITYMINE": 28,
    "ITEM_REMOTEMINE": 29,
    "ITEM_TRIGGER": 30,
    "ITEM_TASER": 31,
    "ITEM_TANKSHELLS": 32,
    "ITEM_BOMBCASE": 33,
    "ITEM_PLASTIQUE": 34,
    "ITEM_FLAREPISTOL": 35,
    "ITEM_PITONGUN": 36,
    "ITEM_BUNGEE": 37,
    "ITEM_DOORDECODER": 38,
    "ITEM_BOMBDEFUSER": 39,
    "ITEM_CAMERA": 40,
    "ITEM_LOCKEXPLODER": 41,
    "ITEM_DOOREXPLODER": 42,
    "ITEM_BRIEFCASE": 43,
    "ITEM_WEAPONCASE": 44,
    "ITEM_SAFECRACKERCASE": 45,
    "ITEM_KEYANALYSERCASE": 46,
    "ITEM_BUG": 47,
    "ITEM_MICROCAMERA": 48,
    "ITEM_BUGDETECTOR": 49,
    "ITEM_EXPLOSIVEFLOPPY": 50,
    "ITEM_POLARIZEDGLASSES": 51,
    "ITEM_DARKGLASSES": 52,
    "ITEM_CREDITCARD": 53,
    "ITEM_GASKEYRING": 54,
    "ITEM_DATATHIEF": 55,
    "ITEM_WATCHIDENTIFIER": 56,
    "ITEM_WATCHCOMMUNICATOR": 57,
    "ITEM_WATCHGEIGERCOUNTER": 58,
    "ITEM_WATCHMAGNETREPEL": 59,
    "ITEM_WATCHMAGNETATTRACT": 60,
    "ITEM_GOLDENEYEKEY": 61,
    "ITEM_BLACKBOX": 62,
    "ITEM_CIRCUITBOARD": 63,
    "ITEM_CLIPBOARD": 64,
    "ITEM_STAFFLIST": 65,
    "ITEM_DOSSIERRED": 66,
    "ITEM_PLANS": 67,
    "ITEM_SPYFILE": 68,
    "ITEM_BLUEPRINTS": 69,
    "ITEM_MAP": 70,
    "ITEM_AUDIOTAPE": 71,
    "ITEM_VIDEOTAPE": 72,
    "ITEM_DATTAPE": 73,
    "ITEM_SPOOLTAPE": 74,
    "ITEM_MICROFILM": 75,
    "ITEM_MICROCODE": 76,
    "ITEM_LECTRE": 77,
    "ITEM_MONEY": 78,
    "ITEM_GOLDBAR": 79,
    "ITEM_HEROIN": 80,
    "ITEM_KEYCARD": 81,
    "ITEM_KEYYALE": 82,
    "ITEM_KEYBOLT": 83,
    "ITEM_SUIT_LF_HAND": 84,
    "ITEM_JOYPAD": 85,
    "ITEM_ROCKETROUND": 86,
    "ITEM_GRENADEROUND": 87,
    "ITEM_TOKEN": 88,
    "ITEM_IDS_MAX": 89,
}
_AMMO_IDS = {
    "AMMO_NONE": 0,
    "AMMO_9MM": 1,
    "AMMO_9MM_2": 2,
    "AMMO_RIFLE": 3,
    "AMMO_SHOTGUN": 4,
    "AMMO_GRENADE": 5,
    "AMMO_ROCKETS": 6,
    "AMMO_REMOTEMINE": 7,
    "AMMO_PROXMINE": 8,
    "AMMO_TIMEDMINE": 9,
    "AMMO_KNIFE": 10,
    "AMMO_GRENADEROUND": 11,
    "AMMO_MAGNUM": 12,
    "AMMO_GGUN": 13,
    "AMMO_DARTS": 14,
    "AMMO_EXPLOSIVEPEN": 15,
    "AMMO_BOMBCASE": 16,
    "AMMO_FLARE": 17,
    "AMMO_PITON": 18,
    "AMMO_DYNAMITE": 19,
    "AMMO_BUG": 20,
    "AMMO_MICRO_CAMERA": 21,
    "AMMO_GEKEY": 22,
    "AMMO_PLASTIQUE": 23,
    "AMMO_WATCH_LASER": 24,
    "AMMO_WATCH_MAGNET": 25,
    "AMMO_UNK": 26,
    "AMMO_CAMERA": 27,
    "AMMO_TANK": 28,
    "AMMO_TOKEN": 29,
}


def _mc_id(tok, table, what):
    """Resolve a modconfig id token: a number, or a symbolic enum name
    (case-insensitive, with or without the ITEM_/AMMO_ prefix). Returns
    (value, name_or_None); value is None when the token resolves to neither."""
    v = _mc_num(tok)
    if v is None and tok:
        key = tok.strip().upper()
        if key not in table:
            key = ("ITEM_" if what == "weapon" else "AMMO_") + key
        v = table.get(key)
    if v is None:
        return None, None
    rev = {n: k for k, n in table.items()}
    return v, rev.get(v)


def _mc_id_note(v, name, what, ln, warnings):
    """Echo the resolved name, and warn on the two ids that are almost always a
    mistake: the enum's zero slot (ITEM_UNARMED / AMMO_NONE -- an override there
    does nothing visible) and an id outside the enum."""
    if name is None:
        warnings.append(f"  modconfig line {ln}: {what} id {v} is outside the "
                        f"known enum -- the override will not be applied to any "
                        f"real {what}")
        return
    if v == 0:
        warnings.append(f"  modconfig line {ln}: {what} id 0 is {name} -- almost "
                        f"certainly not what you meant (ids start at the enum's "
                        f"zero slot: 9mm ammo is 1, the PP7 is item 4)")
    print(f"  modconfig: {what} {v} = {name}")


def _mc_num(s):
    """A Dab number: int base-0 (0x hex ok) or float; None if not numeric."""
    if s is None:
        return None
    t = s.strip()
    try:
        if t.lower().startswith(("0x", "-0x")):
            return int(t, 16)
        v = float(t)
        return int(v) if (v.is_integer() and "." not in t and "e" not in t.lower()) else v
    except (ValueError, TypeError):
        return None


def _mc_tokenize(text):
    """Yield (line, token): ; # // comments to EOL; { } single-char; "strings";
    else a bare word/number up to whitespace/brace/quote."""
    out = []
    for ln, line in enumerate(text.splitlines(), 1):
        i, n = 0, len(line)
        while i < n:
            c = line[i]
            if c in " \t":
                i += 1
            elif c == ";" or c == "#" or line.startswith("//", i):
                break
            elif c in "{}":
                out.append((ln, c)); i += 1
            elif c == '"':
                j = line.find('"', i + 1)
                if j < 0:
                    raise _ImportFailed(f"modconfig line {ln}: unterminated string")
                out.append((ln, line[i + 1:j])); i = j + 1
            else:
                j = i
                while j < n and line[j] not in " \t{}\"":
                    j += 1
                if j > i:
                    out.append((ln, line[i:j]))
                i = j
    return out


def parse_modconfig(path):
    """A mod's modconfig.txt (Dab-grammar data core) -> the "modconfig" manifest
    section ({"weapons":[...],"ammos":[...]}) or None if absent/empty. weapon
    and ammo blocks are collected; unknown top-level keywords are logged and
    their block skipped so a PD-only block keeps the GE part intact."""
    if not os.path.exists(path):
        return None
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        toks = _mc_tokenize(f.read())
    weapons, ammos, pickupqty = [], [], []
    damage, unlocks = None, None
    warnings = []   # D994: id-resolution notes, printed after the parse
    i = 0
    while i < len(toks):
        ln, kw = toks[i]
        j = i + 1
        if kw == "weapon":
            item, iname = (_mc_id(toks[j][1], _ITEM_IDS, "weapon")
                           if (j < len(toks) and toks[j][1] not in "{}")
                           else (None, None))
            if item is None or j + 1 >= len(toks) or toks[j + 1][1] != "{":
                print(f"  modconfig line {ln}: malformed 'weapon'; skipped")
                i = j
                continue
            _mc_id_note(item, iname, "weapon", ln, warnings)
            rec, i = {"item": item}, j + 2
            while i < len(toks) and toks[i][1] != "}":
                if toks[i][1] in _WCFG_FIELDS and i + 1 < len(toks):
                    v = _mc_num(toks[i + 1][1])
                    if v is not None:
                        rec[toks[i][1]] = v
                i += 2
            i += 1  # consume '}'
            weapons.append(rec)
        elif kw == "ammo":
            typ, aname = (_mc_id(toks[j][1], _AMMO_IDS, "ammo")
                          if (j < len(toks) and toks[j][1] not in "{}")
                          else (None, None))
            if typ is None or j + 1 >= len(toks) or toks[j + 1][1] != "{":
                print(f"  modconfig line {ln}: malformed 'ammo'; skipped")
                i = j
                continue
            _mc_id_note(typ, aname, "ammo", ln, warnings)
            rec, i, mx = {"type": typ, "max": None}, j + 2, None
            while i < len(toks) and toks[i][1] != "}":
                if toks[i][1] == "max" and i + 1 < len(toks):
                    mx = _mc_num(toks[i + 1][1]); i += 2
                else:
                    i += 1
            i += 1  # consume '}'
            if mx is None:
                print(f"  modconfig line {ln}: 'ammo' missing max; skipped")
            else:
                rec["max"] = mx; ammos.append(rec)
        elif kw == "damage":
            # damage { global N } -> one global damage multiplier (x the AI/autogun)
            if not (j < len(toks) and toks[j][1] == "{"):
                print(f"  modconfig line {ln}: malformed 'damage'; skipped")
                i = j
                continue
            rec, i = {"global": None}, j + 1
            while i < len(toks) and toks[i][1] != "}":
                if toks[i][1] == "global" and i + 1 < len(toks):
                    v = _mc_num(toks[i + 1][1])
                    if v is not None:
                        rec["global"] = v
                    i += 2
                else:
                    i += 1
            i += 1  # consume '}'
            if rec["global"] is not None:
                damage = rec
        elif kw == "pickupqty":
            # pickupqty { <ammoType> <qty> [ <ammoType> <qty> ... ] }
            if not (j < len(toks) and toks[j][1] == "{"):
                print(f"  modconfig line {ln}: malformed 'pickupqty'; skipped")
                i = j
                continue
            raw, i = [], j + 1
            while i < len(toks) and toks[i][1] != "}":
                raw.append(toks[i][1])
                i += 1
            i += 1  # consume '}'
            # D994: even slots are ammo-type ids (numeric or symbolic), odd
            # slots the quantity.
            nums = []
            for k, t in enumerate(raw):
                if k % 2 == 0:
                    v, nm = _mc_id(t, _AMMO_IDS, "ammo")
                    if v is not None:
                        _mc_id_note(v, nm, "pickup ammo", ln, warnings)
                else:
                    v = _mc_num(t)
                if v is None:
                    print(f"  modconfig line {ln}: 'pickupqty' bad token '{t}'; "
                          f"the rest of the block is ignored")
                    nums = nums[:len(nums) - (len(nums) % 2)]
                    break
                nums.append(v)
            for k in range(0, len(nums) - 1, 2):
                pickupqty.append({"type": nums[k], "qty": nums[k + 1]})
            if len(nums) % 2:
                print(f"  modconfig line {ln}: 'pickupqty' dangling type {nums[-1]}; ignored")
        elif kw == "unlocks":
            # unlocks { all [ N ] } -> enable the D257/D442 "All unlocked" flag
            if not (j < len(toks) and toks[j][1] == "{"):
                print(f"  modconfig line {ln}: malformed 'unlocks'; skipped")
                i = j
                continue
            have, i = None, j + 1
            while i < len(toks) and toks[i][1] != "}":
                if toks[i][1] == "all":
                    have = 1
                    if i + 1 < len(toks):
                        v = _mc_num(toks[i + 1][1])
                        if v is not None:
                            have = v
                        i += 2
                    else:
                        i += 1
                else:
                    i += 1
            i += 1  # consume '}'
            if have is not None:
                unlocks = {"all": have}
        else:
            print(f"  modconfig line {ln}: unknown top-level '{kw}' (PD-only?); skipping")
            i += 1
            # skip any bare args up to a block or the next known keyword
            while i < len(toks) and toks[i][1] not in ("{", "weapon", "ammo", "damage", "pickupqty", "unlocks"):
                i += 1
            if i < len(toks) and toks[i][1] == "{":
                depth = 0
                while i < len(toks):
                    if toks[i][1] == "{":
                        depth += 1
                    elif toks[i][1] == "}":
                        depth -= 1
                        if depth == 0:
                            i += 1
                            break
                    i += 1
    for w in warnings:
        print(w)
    mc = {}
    if weapons:
        mc["weapons"] = weapons
    if ammos:
        mc["ammos"] = ammos
    if pickupqty:
        mc["pickupqty"] = pickupqty
    if damage is not None:
        mc["damage"] = damage
    if unlocks is not None:
        mc["unlocks"] = unlocks
    return mc or None


def scaffold_new_mod(name, out, tree):
    """Create <out>/<name>/ from tools_pc/mods-template/ (the mod-template
    scaffolding): the hand-authored parts of a mod -- modconfig.txt and
    textures/ -- plus a README. The generated parts (files/, segs/,
    .import/) are written by an import and are deliberately absent."""
    template = os.path.join(tree, "tools_pc", "mods-template")
    if not os.path.isdir(template):
        print(f"modprepare: template not found: {template}", file=sys.stderr)
        return 1
    dest = os.path.join(out, name)
    if os.path.exists(dest):
        print(f"modprepare: {dest} already exists; pick another --name or "
              f"delete it", file=sys.stderr)
        return 1
    for dirpath, _dirnames, filenames in os.walk(template):
        rel = os.path.relpath(dirpath, template)
        target_dir = dest if rel == "." else os.path.join(dest, rel)
        os.makedirs(target_dir, exist_ok=True)
        for fn in filenames:
            with open(os.path.join(dirpath, fn), "rb") as f:
                body = f.read()
            # The template says <modname> wherever the author's own name goes.
            body = body.replace(b"<modname>", name.encode("utf-8"))
            with open(os.path.join(target_dir, fn), "wb") as f:
                f.write(body)
    print(f"modprepare: created {dest}")
    print( "  modconfig.txt  gameplay tweaks (weapon/ammo/damage/pickupqty/"
           "unlocks)")
    print( "  textures/      replacement textures, loaded by name -- no "
           "import needed")
    print( "  README.txt     what each part is, and what an import adds")
    print("")
    print(f"Next: edit modconfig.txt, then run the game with --mod {name} "
          f"(textures only), or import the config with:")
    print(f"  python tools_pc/modprepare.py --name {name} --config-only "
          f"--modconfig {os.path.join(dest, 'modconfig.txt')}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--name", required=True, help="mod dir name under --out")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--patch", help="console ROM patch (xdelta/vcdiff/bps/ips)")
    g.add_argument("--rom", help="full mod .z64 (copied as-is)")
    g.add_argument("--new-mod", action="store_true",
                   help="scaffolding: create an empty mod folder from "
                        "tools_pc/mods-template/ (modconfig.txt + textures/ "
                        "+ a README) under --out and exit. Nothing is "
                        "imported; edit the files, then import or just run "
                        "the game.")
    g.add_argument("--config-only", action="store_true",
                   help="M4: a modconfig.txt-only mod (no ROM bytes) — "
                        "imports just the gameplay-config section over the "
                        "vanilla base; requires --modconfig")
    ap.add_argument("--base", help="base ROM (default data/ge007.<region>.z64)")
    ap.add_argument("--region", default="ntsc-final")
    ap.add_argument("--out", default=os.path.join(REPO, "data", "mods"))
    ap.add_argument("--tree", default=REPO,
                    help="tree root for helper-script runs and every "
                         "repo-relative read (the repo root; the bundle's "
                         "prepare-assets/vendor tree when frozen)")
    ap.add_argument("--keep-tmp", action="store_true")
    ap.add_argument("--modconfig",
                    help="M4: a mod-authored modconfig.txt (Dab-grammar data "
                         "core: weapon/ammo) to fold into the manifest's "
                         "modconfig section (runtime applies it into the "
                         "game's tables); absent = vanilla")
    ap.add_argument("--source-name",
                    help="M2: the name to record on the IMPORT.txt 'source:' "
                         "line. The boot importer applies a dropped patch to "
                         "the base ROM and stages the result as a temp .z64, "
                         "so without this the stamp names the temp file "
                         "instead of what the user dropped in (D995).")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args(argv)
    tree = os.path.abspath(a.tree)

    # Scaffolding (--new-mod): copy the tracked template, substitute the mod
    # name, and stop. No base ROM, no import, no stamp.
    if a.new_mod:
        return scaffold_new_mod(a.name, a.out, tree)

    # Any failure after argument parsing writes a failure IMPORT.txt into the
    # dest mod dir (see _write_failure) and exits non-zero.
    tmp = tempfile.mkdtemp(prefix="modprepare-")
    err = None
    try:
        base = a.base or os.path.join(tree, f"data/ge007.{a.region}.z64")
        if not os.path.exists(base):
            raise _ImportFailed(f"base ROM not found: {base}")
        base_rom = load(base)
        if base_rom[:4] != b"\x80\x37\x12\x40":
            raise _ImportFailed(f"{base}: bad N64 magic")
        # M4 config-only mod (D993): a modconfig.txt gameplay tweak with no ROM
        # bytes. No mod ROM, no C1 file tables, no sidecars — just the base ROM
        # compat stamp + the modconfig section (the runtime applies it into the
        # game's tables over the vanilla base). The finally block cleans up the
        # temp dir; a _ImportFailed raise writes a failure IMPORT.txt.
        if a.config_only:
            if not a.modconfig:
                raise _ImportFailed("--config-only needs --modconfig "
                                    "(there are no ROM bytes to import)")
            mc = parse_modconfig(a.modconfig)
            if not mc:
                raise _ImportFailed("--config-only: nothing to import "
                                    "(empty/absent modconfig)")
            dest = os.path.join(a.out, a.name)
            import_dir = os.path.join(dest, ".import")
            os.makedirs(import_dir, exist_ok=True)
            for stale in ("mod.json", "modrom.z64", "modside.bin"):
                sp = os.path.join(dest, stale)
                if os.path.isfile(sp):
                    os.remove(sp)
            manifest = {
                "name": a.name,
                "base_rom_size": len(base_rom),
                "base_rom_sha1": hashlib.sha1(base_rom).hexdigest(),
                "region": a.region,
                "importer_version": IMPORTER_VERSION,
                "rom_size": 0,
                "files": [],
                "sidecars": [],
                "audio": {"redirects": []},
                "modconfig": mc,
            }
            with open(os.path.join(import_dir, "mod.json"), "w",
                      newline="\n") as f:
                json.dump(manifest, f, indent=1)
                f.write("\n")
            with open(os.path.join(dest, "IMPORT.txt"), "w", newline="\n") as f:
                f.write(f"importer: {IMPORTER_VERSION}\n")
                f.write(f"base: {os.path.basename(base)}\n")
                f.write(f"base_sha1: {hashlib.sha1(base_rom).hexdigest()}\n")
                f.write(f"region: {a.region}\n")
                f.write("source: " + (a.source_name or os.path.basename(a.modconfig)) + "\n")
                f.write("config-only: yes (no ROM bytes; modconfig only)\n")
            print(f"[config-only] wrote {dest} "
                  f"({len(mc.get('weapons', []))} weapon, "
                  f"{len(mc.get('ammos', []))} ammo, "
                  f"damage={'yes' if 'damage' in mc else 'no'}, "
                  f"pickupqty={len(mc.get('pickupqty', []))}, "
                  f"unlocks={'yes' if mc.get('unlocks') else 'no'})")
            return 0
        # ------------------------------------------------------------ P1 ---
        print(f"[P1] materialize mod ROM -> {tmp}/modrom.z64")
        if a.patch:
            mp = os.path.join(HERE, "modpatch", "modpatch.exe")
            if not os.path.exists(mp):
                raise _ImportFailed(
                    f"modpatch executable not found at {mp}; pass a full "
                    f"mod ROM via --rom instead")
            r = run([mp, base, a.patch, os.path.join(tmp, "modrom.z64")])
            if r.returncode != 0:
                raise _ImportFailed("modpatch failed (base + patch -> mod ROM)")
        else:
            shutil.copyfile(a.rom, os.path.join(tmp, "modrom.z64"))
        mod_rom = load(os.path.join(tmp, "modrom.z64"))
        if mod_rom[:4] != b"\x80\x37\x12\x40":
            raise _ImportFailed("materialized ROM: bad N64 magic")
        print(f"  base {len(base_rom):,} B -> mod {len(mod_rom):,} B")

        # ------------------------------------------------------------ P2 ---
        print("[P2] C1 file tables (modtable.py)")
        inc = os.path.join(tree, "assets", "obseg",
                           "file_resource_table.inc.c")
        for tag, rom in (("base", base), ("mod", os.path.join(tmp, "modrom.z64"))):
            r = _run_script(os.path.join(HERE, "modtable.py"),
                            [rom, "--names", inc, "--romnames",
                             "--json", os.path.join(tmp, f"{tag}_table.json"),
                             "--filelist-csv", os.path.join(tmp, f"{tag}_filelist.csv")],
                            tree)
            if r != 0:
                raise _ImportFailed(f"modtable failed for {tag}")
        base_tbl = json.load(open(os.path.join(tmp, "base_table.json")))["files"]
        mod_tbl = json.load(open(os.path.join(tmp, "mod_table.json")))["files"]
        if len(base_tbl) != len(mod_tbl):
            print(f"WARNING: table row count differs "
                  f"({len(base_tbl)} base vs {len(mod_tbl)} mod); extra mod "
                  f"rows beyond the vanilla table are ignored at runtime")

        names = table_names(inc)

        # Compiled-table position map (D410): a C1 row index is NOT the
        # file_resource_table[] slot — the compiled per-region table skips
        # NULLFILE and region-excluded rows, so runtime patches must carry the
        # compiled position. gen_romassets resolves the exact compiled order
        # with vanilla ROM offsets; join on offset.
        REGION_SHORT = {"ntsc-final": "u", "pal-final": "e",
                        "jpn-final": "j"}
        rshort = REGION_SHORT[a.region]
        sys.path.insert(0, os.path.join(tree, "scripts"))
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
        for line in open(inc, encoding="latin-1"):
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
        # base: strict (any failure means our reference is broken). --rom
        # pins the base ROM explicitly (the emitters would otherwise read
        # data/ge007.<region>.z64 relative to the tree and ignore --base).
        for script, outdir in ((d43, "van-pcmodels"), (d69, "van-pccg")):
            r = _run_script(script,
                            [a.region, "--rom", base,
                             "--out", os.path.join(tmp, outdir)], tree)
            if r != 0:
                raise _ImportFailed(f"base conversion failed: "
                                    f"{os.path.basename(script)}")
        r = _run_script(d88, [a.region, "--rom", base, "--out",
                               os.path.join(tmp, "van-pccg")], tree)
        if r != 0:
            raise _ImportFailed("base conversion failed: d88_emit.py")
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
        # mod: --soft (capacity overflows are reported, not fatal; a model or
        # setup that does not convert is dropped, so vanilla's serves it)
        mfl = os.path.join(tmp, "mod_filelist.csv")
        chains_json = os.path.join(tmp, "mod_chains.json")
        for script, outdir, extra in (
                (d43, "mod-pcmodels", ["--soft", "--extra-models", extra_csv,
                                       "--chains-json", chains_json]),
                (d69, "mod-pccg", ["--soft"]),
                (d88, "mod-pccg", ["--soft"])):
            r = _run_script(script,
                            [a.region, "--rom", os.path.join(tmp, "modrom.z64"),
                             "--filelist", mfl,
                             "--out", os.path.join(tmp, outdir)] + extra,
                            tree)
            if r != 0:
                raise _ImportFailed(f"mod conversion failed: "
                                    f"{os.path.basename(script)}")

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
        n_conv_same = 0
        n_side_unconv = 0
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
            # D984: a sidecar-class file (model / pccg) never reaches the PC
            # loader as raw N64 bytes. A mod that only recompressed it differs
            # raw but converts identical to vanilla (the vanilla sidecar
            # serves it); one the converters did not produce at all is
            # skipped, since loading it raw faults.
            if is_model_name(rn) or rn in pccg_names:
                if rn in mod_pm or rn in mod_pccg:
                    n_conv_same += 1
                else:
                    n_side_unconv += 1
                    print(f"  WARN: {rn} (mod ctr {ctr}): changed "
                          f"sidecar-class file the converters did not "
                          f"produce; not served")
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
        print(f"  sidecar-class changed raw: {n_conv_same} converted-identical "
              f"(vanilla sidecar serves), {n_side_unconv} unconverted "
              f"(skipped)")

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
        # D1046: the game lists a mod as soon as .import/mod.json exists, and
        # a mid-session import (drag-and-drop) runs while F10 can refresh that
        # list. A re-import drops the old manifest first, so the folder is
        # unlisted while files/ and the band are rewritten.
        old_manifest = os.path.join(import_dir, "mod.json")
        if os.path.isfile(old_manifest):
            os.remove(old_manifest)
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
                raise _ImportFailed(
                    f"FATAL: table_index {ti} claimed by both counter "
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
                raise _ImportFailed(
                    f"FATAL: raw file name {nm!r} (counter {r['counter']}) "
                    f"would be written twice; the per-file layout "
                    f"cannot serve two rows as files/{nm}")
            seen_names.add(nm)
            d = os.path.join(dest, "files")
            # Names are the ROM's own ("bg/bg_cmp_all_p.seg" for the bg
            # rows): '/' separates safe sub-directories; anything that could
            # leave files/ (empty or dot components, '\', ':') is refused.
            if (not nm or any(ch in nm for ch in "\\:")
                    or any(c in ("", ".", "..") for c in nm.split("/"))):
                raise _ImportFailed(
                    f"FATAL: raw file name {nm!r} is not a safe relative name")
            fp = os.path.join(d, *nm.split("/"))
            os.makedirs(os.path.dirname(fp), exist_ok=True)
            with open(fp, "wb") as f:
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
        tex = modtextures.extract(base_rom, mod_rom, a.region, van_root=tree)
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
        # D1030: the PC cast-screen / bondview model buffers (front.c 0x25000,
        # gun.c size_item_buffer 0x23000) are fixed; a mod whose heads/bodies
        # are bigger than vanilla's needs more. d43's chain totals (worst
        # body + head + weapon) go into limits only when they exceed the PC
        # constants, so a mod that fits writes nothing and stays byte-identical.
        try:
            with open(chains_json) as f:
                chains = json.load(f)
        except (OSError, ValueError):
            chains = {}
        lim = {}
        for key, name, pc in (("cast", "cast_buf", 0x25000),
                              ("bondview", "item_buf", 0x23000)):
            need = (int(chains.get(key, 0)) + 0x3F) & ~0x3F
            if need > pc:
                lim[name] = need
        if lim:
            manifest["limits"] = lim
            print(f"  limits: {lim} (PC cast 0x25000 / bondview 0x23000 "
                  f"buffers too small for this mod's worst chain)")
        # M4 modconfig.txt data core: a mod-authored gameplay-config file. Parse
        # the Dab-grammar subset (weapon/ammo) into a "modconfig" manifest
        # section; the runtime applies it into the game's tables. Absent = the
        # section is omitted and vanilla values stand.
        if a.modconfig:
            mc = parse_modconfig(a.modconfig)
            if mc:
                manifest["modconfig"] = mc
        # newline="\n": the runtime JSON parser stops on NUL and the manifest
        # reader does not normalise line endings; CRLF from a Windows default
        # text write bloats the file and (with the pre-D412 unterminated
        # buffer) made the EOF check read out of bounds.
        # D1046: written last and renamed into place, so a list refresh never
        # sees a partial manifest.
        mj_tmp = os.path.join(import_dir, ".mod.json.tmp")
        with open(mj_tmp, "w", newline="\n") as f:
            json.dump(manifest, f, indent=1)
            f.write("\n")
        os.replace(mj_tmp, os.path.join(import_dir, "mod.json"))

        # IMPORT.txt: the human-readable import stamp, mod root (line 1 is
        # the importer version; the machine-readable manifest lives in
        # .import/mod.json).
        base_sha1 = hashlib.sha1(base_rom).hexdigest()
        with open(os.path.join(dest, "IMPORT.txt"), "w", newline="\n") as f:
            f.write(f"importer: {IMPORTER_VERSION}\n")
            f.write(f"base: {os.path.basename(base)}\n")
            f.write(f"base_sha1: {base_sha1}\n")
            f.write(f"region: {a.region}\n")
            f.write("source: " + (a.source_name or os.path.basename(a.patch or a.rom)) + "\n")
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
    except _ImportFailed as e:
        err = str(e)
        print(f"modprepare: {err}", file=sys.stderr)
    except SystemExit as e:
        # a helper raises (modtextures/modprops: SystemExit("<msg>") on a
        # malformed ROM), or an emit run exits in-process through the hook
        if isinstance(e.code, str):
            err = e.code
            print(f"modprepare: {err}", file=sys.stderr)
        else:
            err = f"unexpected exit code {e.code}"
    except Exception as e:
        err = f"{type(e).__name__}: {e}"
        print(f"modprepare: {err}", file=sys.stderr)
        traceback.print_exc()
    finally:
        if err is not None:
            _write_failure(a, err)
        if a.keep_tmp:
            print(f"(temp kept: {tmp})")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    return 1


if __name__ == "__main__":
    sys.exit(main())
