#!/bin/sh
# Build the standalone modpatch CLI (mod-loader plan C2). MSYS2 MINGW64.
set -e
cd "$(dirname "$0")"
gcc -O2 -Wall -I. -o modpatch.exe modpatch.c rompatch.c -lz
echo "built $(pwd)/modpatch.exe"
