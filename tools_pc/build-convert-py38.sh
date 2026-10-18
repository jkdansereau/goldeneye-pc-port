#!/usr/bin/env bash
# build-convert-py38.sh - Windows 7 (Python 3.8) onefile of the asset converter.
#
# Roadmap item: §4 "Windows 7" (issue #98). Windows 7 only runs CPython up to
# 3.8, so the drop-in ge007-convert.exe built for it is frozen under Python
# 3.8.20 (the last 3.8 release) with PyInstaller 6.22.3 (the version CI
# pins; it still supports 3.8). CI freezes the release exe under Python
# 3.13; this is the 3.8 sibling. Output is byte-identical to the 3.13
# reference run on all three ROMs (D980).
#
# Run from anywhere, inside the MSYS2 MINGW64 shell:
#
#     tools_pc/build-convert-py38.sh OUT_DIR
#
# OUT_DIR is created if missing and receives, as untracked scratch:
#     venv/                     uv-managed CPython 3.8.20 venv
#     work/                     PyInstaller work + spec dir
#     dist/ge007-convert.exe    the onefile (Windows 7 target)
#
# No machine-specific defaults: uv is taken from PATH (hard-fail if absent),
# the CPython 3.8.20 interpreter is uv-managed (downloaded on demand), and
# the only path is the OUT_DIR argument.
#
# NOTE: a frozen onefile finds its inputs relative to its own directory
# (prepare-assets.py uses the executable's folder). The shipped bundle
# provides the sibling emit scripts + vendor/ (tools_pc/bundle-win.sh);
# for local runs, copy the full 'prepare-assets' folder layout next to the
# exe (see tools_pc/bundle-win.sh, "asset-prep tool" section).
#
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

OUT="${1:-}"
[ -n "$OUT" ] || { echo "usage: tools_pc/build-convert-py38.sh OUT_DIR" >&2; exit 2; }
OUT="$(mkdir -p "$OUT" && cd "$OUT" && pwd)"

UV="$(command -v uv || true)"
[ -n "$UV" ] || { echo "error: uv not found on PATH (https://docs.astral.sh/uv/) -- required for the managed CPython 3.8.20" >&2; exit 1; }
PY="$OUT/venv/Scripts/python.exe"

# --- 1. Python 3.8.20 venv (last CPython line with Windows 7 support) -------
echo "+ uv venv --python 3.8.20 $OUT/venv"
"$UV" venv --clear --python 3.8.20 "$OUT/venv"

# --- 2. PyInstaller, pinned to the CI version --------------------------------
# Bump it together with .github/workflows/ci.yml. A release that drops 3.8
# makes uv refuse and this hard-fails: never fall back silently -- a
# PyInstaller without 3.8 support is not a Windows 7 candidate.
echo "+ uv pip install pyinstaller==6.22.3"
"$UV" pip install --python "$PY" pyinstaller==6.22.3
"$PY" -c "import PyInstaller, sys
print('+ venv python', sys.version.split()[0], '| PyInstaller', PyInstaller.__version__)
assert (3, 8) <= sys.version_info < (3, 9), 'not a 3.8 venv -- aborting'"

# --- 3. Freeze with the same flags as CI (dist/work/spec under OUT) ---------
echo "+ PyInstaller --onefile ge007-convert -> $OUT/dist"
"$PY" -m PyInstaller --onefile --noconfirm --clean \
    --name ge007-convert \
    --distpath "$OUT/dist" \
    --workpath "$OUT/work" \
    --specpath "$OUT/work" \
    tools_pc/dist/prepare-assets/prepare-assets.py

ls -la "$OUT/dist/ge007-convert.exe"
echo "done: $OUT/dist/ge007-convert.exe"
