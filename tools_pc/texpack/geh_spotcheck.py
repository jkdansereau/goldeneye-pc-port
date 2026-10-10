#!/usr/bin/env python3
"""geh_spotcheck.py — for a handful of join rows, lay the HD pack image next
to the runtime dump (scratch/b0/…/NNNN.ppm) of the matched texnum so a human
(or the model) can eyeball whether the match is right.  Writes one PNG per
row to <outdir> named <texnum>__<stage>_<n>.png.

Usage:
    python geh_spotcheck.py <join.csv> <level09dir> <frontenddir> <packroot>
                            <outdir> [texnum ...]
    (omit texnums to spot-check up to N random matches that have a dump)
"""
import sys, os, csv, glob, random, argparse
from PIL import Image, ImageDraw


def find_dump(tn, dirs):
    for d in dirs:
        for ext in (".ppm", ".rgba"):
            p = os.path.join(d, "%04d%s" % (tn, ext))
            if os.path.isfile(p):
                return p
    return None


def load_any(p):
    if p.endswith(".rgba"):
        data = open(p, "rb").read()
        i = data.index(b"\n", 3); i = data.index(b"\n", i + 1)
        w, h = [int(x) for x in data[4:i + 1].decode().split()]
        import numpy as np
        a = np.frombuffer(data[i + 1:i + 1 + w * h * 4], "uint8").reshape(h, w, 4)
        return Image.fromarray(a, "RGBA")
    return Image.open(p).convert("RGB")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("join"); ap.add_argument("level09"); ap.add_argument("frontend")
    ap.add_argument("packroot"); ap.add_argument("outdir")
    ap.add_argument("texnums", nargs="*")
    ap.add_argument("--n", type=int, default=10)
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    rows = list(csv.DictReader(open(a.join, newline="")))
    if a.texnums:
        want = {int(t) for t in a.texnums}
        rows = [r for r in rows if int(r["texnum"]) in want]
    else:
        # random sample of matches that have a dump
        dirs = [a.level09, a.frontend]
        cands = [r for r in rows if find_dump(int(r["texnum"]), dirs)]
        random.seed(1)
        rows = random.sample(cands, min(a.n, len(cands)))
    dirs = [a.level09, a.frontend]
    for i, r in enumerate(rows):
        tn = int(r["texnum"])
        src = os.path.join(a.packroot, r["pack_relpath"].replace("/", os.sep))
        dump = find_dump(tn, dirs)
        if not os.path.isfile(src):
            print("skip (no src): %s" % src); continue
        hd = Image.open(src).convert("RGB")
        panel_w = 256
        hd.thumbnail((panel_w, panel_w))
        canvas = Image.new("RGB", (panel_w * 2 + 12, panel_w + 26), (30, 30, 30))
        canvas.paste(hd, (4, 4))
        d = ImageDraw.Draw(canvas)
        d.text((4, panel_w + 8), "HD %s" % os.path.basename(src)[:34], fill=(255, 255, 120))
        if dump:
            dv = load_any(dump).convert("RGB")
            dv.thumbnail((panel_w, panel_w))
            canvas.paste(dv, (panel_w + 8, 4))
            d.text((panel_w + 8, panel_w + 8),
                   "dump %s (match=%s stg=%s)" % (os.path.basename(dump),
                                                  r["method"], r.get("stage", "")),
                   fill=(120, 255, 255))
        else:
            d.text((panel_w + 8, 4), "NO DUMP for %d" % tn, fill=(255, 80, 80))
        out = os.path.join(a.outdir, "%04d__%s_%02d.png" %
                           (tn, r.get("stage", "flat") or "flat", i))
        canvas.save(out)
        print("%-5d %s  method=%s stg=%s -> %s" %
              (tn, os.path.basename(r["pack_relpath"])[:40], r["method"],
               r.get("stage", ""), os.path.basename(out)))


if __name__ == "__main__":
    main()
