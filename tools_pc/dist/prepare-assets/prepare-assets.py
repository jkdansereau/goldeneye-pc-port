#!/usr/bin/env python3
"""One-time asset preparation for the GoldenEye 007 PC port (alpha).

The port loads PC-layout model / display-list / collision / nav data from two
directories that are derived from a *GoldenEye* ROM and therefore are NOT
shipped in this package:

    data/pcmodels-<region>/   (pcmodels.bin + manifest.csv)
    data/pccg-<region>/       (pccg.bin    + manifest.csv)

This script regenerates them from a ROM you legally own. It calls only the
Python standard library -- no compiler, no N64 toolchain, no network. The
conversion is deterministic: the same ROM always produces byte-identical
output.

Usage (from the folder this script lives in, or anywhere):

    python prepare-assets.py [--rom PATH] [--out DIR] [--keep-temp]

By default it looks for the ROM at  <bundle>/data/*.z64  (and a few other
obvious spots), verifies its SHA-1 to pick the region, and writes the two
directories under  <bundle>/data/ , where <bundle> is the folder that
contains this "prepare-assets" folder (i.e. next to ge007.x86_64.exe).
"""

import argparse
import hashlib
import os
import runpy
import shutil
import subprocess
import sys
from pathlib import Path

# Freeze anchor (D1236). PyInstaller bundles only the stdlib modules this entry
# script imports. The mod importer (modprepare, modtable, modtextures,
# modprops, gen_romassets) and the emit scripts are loose .py files loaded
# from the exe's folder at run time, so their own imports are invisible to the
# freeze: the v0.7.0 onefile shipped without json/csv and every mod import
# died with "No module named 'json'". Name every stdlib module those files
# use here; `--check-imports` (run by the bundle scripts) proves the set.
import ast  # noqa: F401,E402  (used by --check-imports)
import csv  # noqa: F401,E402
import glob  # noqa: F401,E402
import importlib  # noqa: F401,E402
import json  # noqa: F401,E402
import re  # noqa: F401,E402
import struct  # noqa: F401,E402
import tempfile  # noqa: F401,E402
import traceback  # noqa: F401,E402
import zlib  # noqa: F401,E402

# When frozen (PyInstaller --onefile, shipped as ge007-convert in the release
# bundle) __file__ is not the install location — the exe lives inside the
# prepare-assets/ folder next to vendor/, so use the executable's directory.
FROZEN = getattr(sys, "frozen", False)
if FROZEN:
    HERE = Path(sys.executable).resolve().parent
else:
    HERE = Path(__file__).resolve().parent
VENDOR = HERE / "vendor"

# SHA-1 of each supported retail ROM (big-endian .z64) -> region id the
# emit scripts expect. Mirrors ge007.{u,e,j}.sha1 in the source tree.
ROM_SHA1 = {
    "abe01e4aeb033b6c0836819f549c791b26cfde83": "ntsc-final",  # NTSC-U (US)
    "167c3c433dec1f1eb921736f7d53fac8cb45ee31": "pal-final",   # PAL (EU)
    "2a5dade32f7fad6c73c659d2026994632c1b3174": "jpn-final",   # NTSC-J (JP)
}

# (script, args, produces) — run in order. d88 has no output of its own: it
# appends the 21 solo + 13 multiplayer stage-setup files to the pccg dir d69 just made,
# and --regen makes that idempotent.
EMIT_STEPS = (
    ("d43_emit.py", (),          "pcmodels-{region}/pcmodels.bin"),
    ("d69_emit.py", (),          "pccg-{region}/pccg.bin"),
    ("d88_emit.py", ("--regen",), "pccg-{region}/pccg.bin"),
)
OUTPUT_DIRS = ("pcmodels-{region}", "pccg-{region}")


def die(msg):
    print(f"\nprepare-assets: error: {msg}\n", file=sys.stderr)
    sys.exit(1)


def sha1_of(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_rom(explicit, bundle_root):
    if explicit:
        p = Path(explicit).expanduser()
        if not p.is_file():
            die(f"--rom {p} : not a file")
        return p
    search = []
    for base in (bundle_root, bundle_root / "data", HERE, HERE / "vendor" / "data"):
        search += sorted(base.glob("*.z64")) + sorted(base.glob("*.n64")) + sorted(base.glob("*.v64"))
    # de-dup, keep order
    seen, cand = set(), []
    for p in search:
        if p.resolve() not in seen:
            seen.add(p.resolve())
            cand.append(p)
    if not cand:
        die("no .z64 ROM found. Put your GoldenEye ROM at "
            f"{bundle_root / 'data'} (create the 'data' folder) or pass --rom PATH.")
    if len(cand) > 1:
        print("prepare-assets: multiple ROM candidates found:")
        for p in cand:
            print(f"    {p}")
        print("prepare-assets: using the first; pass --rom PATH to choose.")
    return cand[0]


def run_emit(script, argv_tail, cwd):
    """Run one emit script with CWD=cwd. Unfrozen: a subprocess (as before).
    Frozen: in-process via runpy — there is no user Python to exec. The
    scripts are pure-stdlib; d88 also imports its sibling d88_propdefs, so
    this directory must be on sys.path for the duration (run_path does NOT
    do that — only a real `python script.py` launch does)."""
    if not FROZEN:
        r = subprocess.run([sys.executable, str(HERE / script), *argv_tail], cwd=cwd)
        return r.returncode
    # Frozen sys.executable carries Windows backslashes on MSYS2; the
    # import machinery wants a plain directory string.
    here = str(HERE).replace("\\", "/")
    old_argv, old_cwd = sys.argv, os.getcwd()
    sys.argv = [here + "/" + script, *argv_tail]
    sys.path.insert(0, here)
    os.chdir(cwd)
    rc = 0
    try:
        runpy.run_path(here + "/" + script, run_name="__main__")
    except SystemExit as e:
        rc = e.code if isinstance(e.code, int) else (1 if e.code else 0)
    finally:
        sys.argv = old_argv
        sys.path.pop(0)
        os.chdir(old_cwd)
    return rc


def check_imports():
    """D1236 gate: parse every .py beside this program (and under vendor/) and
    import each module they name that is not one of those files. Frozen, this
    runs inside the onefile, so a stdlib module missing from the freeze fails
    here instead of at a player's first mod import. Nothing is executed beyond
    the imports themselves."""
    files = sorted(HERE.glob("*.py")) + sorted(VENDOR.rglob("*.py"))
    local = {p.stem for p in files}
    missing, checked = [], set()
    for p in files:
        try:
            tree = ast.parse(p.read_text(encoding="utf-8"), filename=str(p))
        except (OSError, SyntaxError, UnicodeDecodeError) as e:
            missing.append(f"{p.name}: unreadable ({e})")
            continue
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                names = [a.name for a in node.names]
            elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
                names = [node.module]
            else:
                continue
            for name in names:
                if name.split(".")[0] in local or name in checked:
                    continue
                checked.add(name)
                try:
                    importlib.import_module(name)
                except ImportError as e:
                    missing.append(f"{p.name}: import {name} ({e})")
    for m in missing:
        print(f"prepare-assets: check-imports: MISSING {m}", file=sys.stderr)
    print(f"prepare-assets: check-imports: {len(files)} files, {len(checked)} modules, "
          f"{len(missing)} missing{' (frozen)' if FROZEN else ''}")
    return 1 if missing else 0


def main():
    ap = argparse.ArgumentParser(description="Generate the GoldenEye PC port's ROM-derived asset dirs.")
    ap.add_argument("--rom", help="path to your .z64 ROM (default: auto-detect near the bundle); "
                                  "the BASE ROM with --mod-import")
    ap.add_argument("--out", help="bundle root to write data/ into (default: the folder holding prepare-assets); "
                                  "the mods dir with --mod-import")
    ap.add_argument("--mod-import", metavar="NAME",
                    help="import a full mod ROM into the mods/ tree (mod-loader M2): "
                         "--rom is the base ROM (region from its SHA-1), --mod-rom the "
                         "mod image, --out the mods dir (default: <bundle>/mods)")
    ap.add_argument("--mod-rom", help="full mod .z64, for --mod-import")
    ap.add_argument("--mod-source", metavar="NAME",
                    help="with --mod-import: the file the user actually "
                         "dropped in, recorded on the IMPORT.txt 'source:' "
                         "line. The engine applies a dropped patch to the "
                         "base ROM and stages the result as a temp .z64, so "
                         "without this the stamp names the temp file (D995).")
    ap.add_argument("--keep-temp", action="store_true", help="keep the temporary ROM copy under vendor/data/")
    ap.add_argument("--check-imports", action="store_true",
                    help="build gate (D1236): confirm every module the loose .py files beside this "
                         "program import is available to it, then exit (0 = all present)")
    args = ap.parse_args()

    if args.check_imports:
        sys.exit(check_imports())

    if args.mod_import:
        if not VENDOR.is_dir():
            die(f"missing {VENDOR} -- this script must stay inside the 'prepare-assets' folder from the zip.")
        if not (HERE / "modprepare.py").is_file():
            die(f"missing {HERE / 'modprepare.py'} (the mod importer; see tools_pc/bundle-win.sh)")
        sys.exit(mod_import(args))

    if not VENDOR.is_dir():
        die(f"missing {VENDOR} -- this script must stay inside the 'prepare-assets' folder from the zip.")
    for script, _extra, _produces in EMIT_STEPS:
        if not (HERE / script).is_file():
            die(f"missing {HERE / script}")
    if not (HERE / "d88_propdefs.py").is_file():
        die(f"missing {HERE / 'd88_propdefs.py'} (imported by d88_emit.py)")

    bundle_root = Path(args.out).expanduser().resolve() if args.out else HERE.parent

    rom = find_rom(args.rom, bundle_root)
    print(f"prepare-assets: ROM      {rom}")
    digest = sha1_of(rom)
    region = ROM_SHA1.get(digest)
    if region is None:
        die(f"ROM SHA-1 {digest} is not a recognised retail GoldenEye 007 image.\n"
            "         Supported: NTSC-U (US), PAL (EU) and JP (NTSC-J), big-endian .z64.\n"
            "         A byte-swapped (.n64/.v64) or overdumped ROM will not work -- convert to .z64 first.")
    print(f"prepare-assets: SHA-1    {digest}  ->  region '{region}'")

    # The emit scripts assume CWD is a tree with scripts/ assets/ data/ .
    work = VENDOR
    (work / "data").mkdir(exist_ok=True)
    staged_rom = work / "data" / f"ge007.{region}.z64"
    if not (staged_rom.exists() and staged_rom.stat().st_size == rom.stat().st_size):
        shutil.copy2(rom, staged_rom)

    # Fresh start so a re-run is deterministic (d69 recreates its dir; d88
    # --regen edits it in place).
    for d in OUTPUT_DIRS:
        p = work / "data" / d.format(region=region)
        if p.exists():
            shutil.rmtree(p)

    for script, extra, produces in EMIT_STEPS:
        print(f"prepare-assets: running  {script} {region} {' '.join(extra)} ...")
        rc = run_emit(script, (region, *extra), work)
        if rc != 0:
            die(f"{script} exited {rc}")
        want = work / "data" / produces.format(region=region)
        if not want.is_file():
            die(f"{script} did not produce {want}")

    dest_data = bundle_root / "data"
    dest_data.mkdir(parents=True, exist_ok=True)
    for d in OUTPUT_DIRS:
        src = work / "data" / d.format(region=region)
        dest = dest_data / d.format(region=region)
        if dest.resolve() == src.resolve():
            continue
        if dest.exists():
            shutil.rmtree(dest)
        shutil.move(str(src), str(dest))
        n = sum(1 for _ in dest.rglob("*") if _.is_file())
        print(f"prepare-assets: wrote    {dest}  ({n} files)")

    if not args.keep_temp and staged_rom.exists() and staged_rom.resolve() != rom.resolve():
        staged_rom.unlink()

    print("\nprepare-assets: done. You can now run the game from the bundle folder.")
    print(f"                (Your ROM must also be at {dest_data / f'ge007.{region}.z64'} for the game itself.)")


def mod_import(args):
    """M2: import a full mod ROM into the mods/ tree through modprepare.
    The engine will do this at boot for a patch or full mod ROM dropped
    into mods/ (the player has no Python, so under the frozen exe the
    helper scripts run in-process). Returns modprepare's exit code."""
    if not args.mod_rom:
        die(f"--mod-import {args.mod_import} needs --mod-rom (the full mod .z64)")
    rom = Path(args.rom).expanduser()
    if not rom.is_file():
        die(f"--rom {rom} : not a file (with --mod-import, --rom is the BASE ROM)")
    digest = sha1_of(rom)
    region = ROM_SHA1.get(digest)
    if region is None:
        die(f"base ROM SHA-1 {digest} is not a recognised retail GoldenEye 007 image.\n"
            "         Supported: NTSC-U (US), PAL (EU) and JP (NTSC-J), big-endian .z64.")
    print(f"prepare-assets: base    {rom}")
    print(f"prepare-assets: SHA-1   {digest}  ->  region '{region}'")
    print(f"prepare-assets: mod     {args.mod_rom}  --mod-import {args.mod_import}")

    # Stage the base ROM into vendor/data/ exactly as normal mode does (the
    # emit scripts run with CWD=vendor; modprepare is told the staged path).
    work = VENDOR
    (work / "data").mkdir(parents=True, exist_ok=True)
    staged_rom = work / "data" / f"ge007.{region}.z64"
    if not (staged_rom.exists() and staged_rom.stat().st_size == rom.stat().st_size):
        shutil.copy2(rom, staged_rom)

    # modprepare and its helpers (modtable/modtextures/modprops, d43/d69/d88)
    # are sibling .py files next to this script in the bundle -- not
    # PyInstaller-bundled modules (they are loaded from the exe's folder at
    # runtime, exactly like the emit scripts). Frozen: the exe's dir is not
    # on sys.path, so add it (same normalisation as run_emit).
    here = str(HERE).replace("\\", "/") if FROZEN else str(HERE)
    if here not in sys.path:
        sys.path.insert(0, here)
    import modprepare  # noqa: E402  (sibling .py, resolved via the folder)

    # Frozen: there is no user Python to spawn, so modprepare's helper
    # scripts run in-process through run_emit. Unfrozen: modprepare's own
    # subprocess default (SCRIPT_RUNNER stays unset).
    if FROZEN:
        def _script_runner(basename, script_args, cwd):
            if not (HERE / basename).is_file():
                print(f"prepare-assets: missing {HERE / basename} "
                      f"(needed by modprepare)", file=sys.stderr)
                return 1
            return run_emit(basename, tuple(script_args), cwd)
        modprepare.SCRIPT_RUNNER = _script_runner

    modsdir = (Path(args.out).expanduser().resolve() if args.out
               else HERE.parent / "mods")
    rc = modprepare.main([
        "--name", args.mod_import,
        "--rom", str(Path(args.mod_rom).expanduser()),
        "--base", str(staged_rom),
        "--region", region,
        "--out", str(modsdir),
        "--tree", str(VENDOR),
        "--quiet",
    ] + (["--source-name", args.mod_source] if args.mod_source else []))
    if rc == 0:
        print(f"\nprepare-assets: mod '{args.mod_import}' imported "
              f"-> {modsdir / args.mod_import}")
    else:
        print(f"\nprepare-assets: mod import failed (exit {rc}); see "
              f"{modsdir / args.mod_import / 'IMPORT.txt'}", file=sys.stderr)
    # Drop the staged copy, as normal mode does.
    if not args.keep_temp and staged_rom.exists() \
            and staged_rom.resolve() != rom.resolve():
        staged_rom.unlink()
    return rc


if __name__ == "__main__":
    main()
