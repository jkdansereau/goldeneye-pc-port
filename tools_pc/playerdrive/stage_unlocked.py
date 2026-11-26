#!/usr/bin/env python3
# stage_unlocked.py <src game dir> <dst game dir> -- throwaway copy of a game install with every mission
# unlocked the way a player would do it (F10 Game > All unlocked, i.e. Game.AllUnlocked = 1 in the ini).
# The source install is only read. Works on Windows, macOS and Linux.
import os, re, shutil, sys
src, dst = sys.argv[1], sys.argv[2]
if os.path.exists(dst): shutil.rmtree(dst)
shutil.copytree(src, dst, ignore=shutil.ignore_patterns("screenshots", "*.crash.log"))
ini = os.path.join(dst, "data", "ge007.ini")
s = open(ini, encoding="utf-8").read() if os.path.exists(ini) else ""
if re.search(r"(?m)^AllUnlocked\s*=", s):
    s = re.sub(r"(?m)^AllUnlocked\s*=.*$", "AllUnlocked = 1", s)
elif re.search(r"(?m)^\[Game\]\s*$", s):
    s = re.sub(r"(?m)^\[Game\]\s*$", "[Game]\nAllUnlocked = 1", s, count=1)
else:
    s += "\n[Game]\nAllUnlocked = 1\n"
open(ini, "w", encoding="utf-8", newline="\n").write(s)
for f in ("ge007.log",):
    p = os.path.join(dst, "data", f)
    if os.path.exists(p): os.remove(p)
print("staged %s -> %s (AllUnlocked = 1)" % (src, dst))
