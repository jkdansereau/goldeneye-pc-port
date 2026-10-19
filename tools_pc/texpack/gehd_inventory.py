#!/usr/bin/env python3
"""gehd_inventory.py - enumerate every GoldenEye-007-HD pack PNG and its current
bucket: joined (gehd_join.csv [+ extra]), font-fingerprint (UI/Letters, D637),
hacks (model-pack domain), duplicate-of-joined (identical decoded pixels),
unmatched.  Pack path is an argument; nothing is copied into the repo.

  python gehd_inventory.py --packroot <pack> [--join J] [--extra X] [--out inv.csv]
"""
import os, sys, csv, hashlib, argparse, collections
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))


def pixhash(path):
    im = Image.open(path).convert("RGBA")
    return hashlib.md5(im.tobytes() + bytes(str(im.size), "ascii")).hexdigest()


def walk(packroot):
    out = []
    for dp, _d, fs in os.walk(packroot):
        for f in fs:
            if f.lower().endswith(".png"):
                out.append(os.path.relpath(os.path.join(dp, f), packroot).replace("\\", "/"))
    return sorted(out)


def inventory(packroot, joins):
    rels = walk(packroot)
    joined = {}
    for j in joins:
        if os.path.isfile(j):
            for r in csv.DictReader(open(j, newline="")):
                joined.setdefault(r["pack_relpath"], r)
    hashes = {r: pixhash(os.path.join(packroot, r)) for r in rels}
    byhash = collections.defaultdict(list)
    for r, h in hashes.items():
        byhash[h].append(r)
    rows = []
    for r in rels:
        if r.startswith("Hacks/"):
            b = "hacks"
        elif r in joined:
            b = "joined"
        elif r.startswith("UI/Letters/"):
            b = "font-fp"
        else:
            twin = [x for x in byhash[hashes[r]] if x != r and x in joined]
            b = "duplicate-of-joined" if twin else "unmatched"
        rows.append((r, b, hashes[r]))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--packroot", required=True)
    ap.add_argument("--join", default=os.path.join(HERE, "gehd_join.csv"))
    ap.add_argument("--extra", default=None)
    ap.add_argument("--out", default=None)
    a = ap.parse_args()
    rows = inventory(a.packroot, [a.join] + ([a.extra] if a.extra else []))
    c = collections.Counter(b for _, b, _ in rows)
    for k, v in sorted(c.items()):
        print("%-22s %d" % (k, v))
    print("%-22s %d" % ("TOTAL", len(rows)))
    if a.out:
        with open(a.out, "w", newline="") as f:
            w = csv.writer(f); w.writerow(["pack_relpath", "bucket", "pixhash"]); w.writerows(rows)


if __name__ == "__main__":
    main()
