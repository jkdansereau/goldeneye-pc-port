#!/usr/bin/env python3
"""Regenerate the _ITEM_IDS / _AMMO_IDS tables in tools_pc/modprepare.py from
src/bondconstants.h (D994).

The modconfig.txt grammar keys weapon/ammo/pickupqty blocks by raw enum value,
so the importer resolves and echoes the name of every id. Run this after the
ITEM_IDS or AMMOTYPE enum changes:

    python tools_pc/gen_modconfig_ids.py           # rewrite the tables in place
    python tools_pc/gen_modconfig_ids.py --check   # exit 1 if they are stale
"""
import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(ROOT, "src", "bondconstants.h")
TARGET = os.path.join(ROOT, "tools_pc", "modprepare.py")

# Aliases/sentinels that are not real ids and must not shadow a real name.
SKIP = {"ITEM_NOTHING", "AMMOTYPE_GLOBAL_MAX", "AMMOTYPE_MAX"}


def parse_enum(text, name):
    """(name, value) pairs of `typedef enum <name> { ... } <name>;`, honouring
    `= <int>` and `= <earlier member>` and skipping // comments."""
    m = re.search(r"typedef enum %s\s*\{(.*?)\}\s*%s;" % (name, name), text, re.S)
    if not m:
        raise SystemExit("%s: enum %s not found" % (HEADER, name))
    body = re.sub(r"//.*", "", m.group(1))
    val, out = 0, []
    for part in body.split(","):
        part = part.strip()
        if not part:
            continue
        if "=" in part:
            n, v = [x.strip() for x in part.split("=", 1)]
            if re.fullmatch(r"-?\d+", v):
                val = int(v)
            else:
                known = dict(out)
                if v not in known:
                    continue
                val = known[v]
            out.append((n, val))
        else:
            out.append((part, val))
        val += 1
    return out


def table(pairs):
    seen, lines = set(), []
    for n, v in pairs:
        if n in SKIP or v < 0 or n in seen:
            continue
        seen.add(n)
        lines.append('    "%s": %d,' % (n, v))
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="exit 1 if the tables are stale instead of rewriting")
    a = ap.parse_args()

    with open(HEADER, encoding="utf-8", errors="replace") as f:
        hdr = f.read()
    items = table(parse_enum(hdr, "ITEM_IDS"))
    ammos = table(parse_enum(hdr, "AMMOTYPE"))

    with open(TARGET, "rb") as f:
        src = f.read().decode("utf-8")
    new = src
    for var, body in (("_ITEM_IDS", items), ("_AMMO_IDS", ammos)):
        pat = re.compile(r"^%s = \{\n.*?^\}" % var, re.S | re.M)
        if not pat.search(new):
            raise SystemExit("%s: %s table not found" % (TARGET, var))
        new = pat.sub("%s = {\n%s\n}" % (var, body), new, count=1)

    if new == src:
        print("modprepare.py id tables up to date")
        return 0
    if a.check:
        print("modprepare.py id tables are STALE; run "
              "python tools_pc/gen_modconfig_ids.py", file=sys.stderr)
        return 1
    with open(TARGET, "wb") as f:
        f.write(new.encode("utf-8"))
    print("rewrote the id tables in tools_pc/modprepare.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
