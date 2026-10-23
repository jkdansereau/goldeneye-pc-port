#!/usr/bin/env python3
"""Three-region -fsyntax-only sweep (the AGENTS.md verification ritual step 0).

Pulls the REAL compile flags for each source from a build dir's
compile_commands.json, strips the region-def set, and re-runs the compile under
each REGION_DEFS set from CMakeLists.txt. That avoids the classic failure mode
of a hand-written include list (a file that passes locally with the wrong -I set
is not a pass).

Usage:
  python tools_pc/syntax_regions.py port/src/audio.c [more sources...]
  python tools_pc/syntax_regions.py --build build-pc-pal --source-list SRC_GAME ...

Exit 0 = all regions parse for every file; exit 1 = at least one failure.
Region defs live in CMakeLists.txt (REGION_DEFS); keep this script's table in
sync with it (the same table the PC build uses).
"""
import argparse
import json
import os
import re
import shlex
import subprocess
import sys

# Mirrors CMakeLists.txt REGION_DEFS (AGENTS.md non-negotiable 3). Used only as a
# fallback: the table below is re-derived from CMakeLists.txt at run time when that
# file is readable, and the script says which source it used.
REGIONS = {
    "ntsc-final": ["-DVERSION_US", "-DLANG_US", "-DREFRESH_NTSC", "-DLEFTOVERDEBUG",
                   "-DLEFTOVERSPECTRUM", "-DBUGFIX_R0", "-DBYTEMATCH"],
    "pal-final": ["-DVERSION_EU", "-DLANG_EU", "-DREFRESH_PAL", "-DBUGFIX_R1",
                  "-DBUGFIX_R2", "-DBYTEMATCH"],
    "jpn-final": ["-DVERSION_JP", "-DLANG_JP", "-DREFRESH_NTSC", "-DBUGFIX_R1",
                  "-DLEFTOVERDEBUG", "-DLEFTOVERSPECTRUM", "-DBYTEMATCH"],
}


def regions_from_cmakelists(path="CMakeLists.txt"):
    """Parse `ROMID STREQUAL "<romid>"` + its `set(REGION_DEFS ...)` block."""
    if not os.path.exists(path):
        return None
    text = open(path, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r'REGION_DEFS\s+([^)]*)\)', text):
        head = text[:m.start()]
        rid = re.findall(r'STREQUAL\s+"([a-z0-9-]+)"', head)
        if not rid:
            continue
        defs = [d for d in m.group(1).split() if d.startswith("-D")]
        if defs:
            out[rid[-1]] = defs
    return out or None

# Macros the sweep owns (everything REGION_DEFS sets, plus the romid-derived
# PAL/NTSC/JP numeric macros CMakeLists adds from the romid).
REGION_MACROS = {
    "VERSION_US", "VERSION_EU", "VERSION_JP", "VERSION_SWEDE", "VERSION_GRENT",
    "LANG_US", "LANG_EU", "LANG_JP", "REFRESH_NTSC", "REFRESH_PAL",
    "BUGFIX_R0", "BUGFIX_R1", "BUGFIX_R2", "BYTEMATCH", "LEFTOVERDEBUG",
    "LEFTOVERSPECTRUM", "EU_DEBUG", "JP_BLOOD", "NO_SMASHING", "NO_TAGPING",
    "DEBUG_MODE", "FIG", "SINGLELEVEL", "PAL", "NTSC", "JP",
}


def load_entries(build_dir):
    path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.exists(path):
        sys.exit(f"error: {path} not found (configure a build dir first, e.g. "
                 f"./build-pc.sh ntsc-final with CMAKE_EXPORT_COMPILE_COMMANDS=ON)")
    root = os.path.abspath(os.getcwd()).replace("\\", "/")
    out = {}
    for e in json.load(open(path)):
        f = e["file"].replace("\\", "/")
        e["file"] = f
        out[f] = e
        if f.startswith(root + "/"):
            out[f[len(root) + 1:]] = e
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sources", nargs="*", help="source paths to syntax-check")
    ap.add_argument("--build", default="build-pc", help="build dir holding compile_commands.json")
    ap.add_argument("--cc", default=None, help="compiler to use (default: the one in compile_commands.json)")
    args = ap.parse_args()
    if not args.sources:
        sys.exit("error: give at least one source path")

    regions = regions_from_cmakelists()
    if regions:
        print(f"(region defs parsed from CMakeLists.txt: {', '.join(sorted(regions))})")
    else:
        regions = REGIONS
        print("(region defs from the built-in table - CMakeLists.txt not readable; verify it matches)")

    entries = load_entries(args.build)
    root = os.getcwd()
    failures = []
    for src in args.sources:
        key = os.path.relpath(os.path.abspath(src), root).replace("\\", "/")
        e = entries.get(key) or entries.get(os.path.abspath(src).replace("\\", "/"))
        if e is None:
            # Not in the compile set (a file the build doesn't compile, or a new file).
            # Fall back to the flags of the nearest compiled sibling so the sweep still
            # means something - same directory first, then any port/src entry.
            parent = os.path.dirname(key)
            sib = next((v for k, v in entries.items()
                        if k.endswith(".c") and os.path.dirname(k) == parent), None)
            if sib is None:
                sib = next((v for k, v in entries.items()
                            if k.endswith(".c") and "port/src/" in k), None)
            if sib is None:
                print(f"SKIP {src}: not in {args.build}/compile_commands.json and no sibling entry")
                failures.append((src, "not-in-compile-set"))
                continue
            print(f"note: {src} is not in the compile set; using sibling C flags from {sib['file']}")
            e = sib
        command = e.get("command")
        if command is None:
            command = " ".join(shlex.quote(a) for a in e["arguments"])
        # compile_commands.json on Windows carries backslashed paths; shlex would eat them.
        command = command.replace("\\", "/")
        argv = shlex.split(command)
        prog = args.cc or argv[0]
        prog = prog.replace("\\", "/")
        keep = []
        i = 1
        n = len(argv)
        while i < n:
            a = argv[i]
            if a.startswith("-D"):
                name = a[2:].split("=")[0]
                if name not in REGION_MACROS:
                    keep.append(a)
                i += 1
                continue
            if a in ("-fsyntax-only", "-c"):
                i += 1
                continue
            if a == "-o":
                i += 2
                continue
            if a.startswith("-o"):
                i += 1
                continue
            if a == os.path.abspath(key).replace("\\", "/") or a == key or a.endswith(key.split("/")[-1]):
                i += 1
                continue
            keep.append(a)
            i += 1
        # Force the build dir's own generated headers (versioninfo.h etc.) to resolve.
        keep.append("-I" + os.path.abspath(args.build).replace("\\", "/"))
        for region, defs in regions.items():
            cmd = [prog, "-fsyntax-only"] + defs + keep + [key]
            if os.environ.get("SYNTAX_VERBOSE"):
                print("RUN:", " ".join(cmd))
            r = subprocess.run(cmd, capture_output=True, text=True, cwd=root)
            errs = [l for l in (r.stderr or "").splitlines() if " error: " in l or "fatal error" in l]
            tag = f"{src} [{region}]"
            if r.returncode == 0:
                print(f"PASS {tag}")
            else:
                print(f"FAIL {tag} rc={r.returncode}")
                for l in errs[:4]:
                    print("   ", l)
                failures.append((src, region))
    if failures:
        print(f"\n{len(failures)} failure(s): " + ", ".join(f"{s}:{r}" for s, r in failures))
        return 1
    print("\nall regions parse for every source listed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
