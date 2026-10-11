#!/usr/bin/env python3
"""Vision-pass sheet renderer (texpack brief 2, task B).

Renders contact sheets for the vision judge, in the *same* cell-label
convention as content_scorer.py's contact sheets (PACK cell + top-5 vanilla
cells labelled "tn NNNN sim 0.NNNN") but with two changes that make the
"same artwork?" judgement tractable:

  * the vanilla cells are dither-blurred (the 1/2x LANCZOS round-trip the
    structural scorer itself uses, content_scorer._blur) so the N64 dither
    pattern and 128-px tile seams do not dominate the small cell;
  * cells are 320 px (vs 256) so the pattern/layout is actually readable.

Nothing here touches the existing scratch/join_review/ sheets or
content_scorer.py; output goes to a fresh directory.

Two modes:

  selftest  -- the ground-truth self-measurement: a sample of the 256
               exact-CRC pairs (scratch/gehd_join_256.csv), candidate pool
               = the PNG's B3 geometric candidates (join_ambiguity.csv)
               UNION ALL 256 exact-CRC texnums (the correct answer is in
               the pool; the other 255 answers are NOT removed -- the hard,
               honest setup the brief specifies).  The sheet labels carry
               only (texnum, structural sim); the ground truth is never
               shown on the sheet.  Manifest: sheet, pack_relpath,
               true_tn, pool_n, top5, sims, true_in_top5, true_rank.
  queue     -- one sheet per group representative of the prioritised queue
               (queue_prioritised.csv), same top-5 structural candidates as
               the original pipeline (join_ranked.csv), so the vision
               judgement is over the same options the human would see.

Machine paths (pack root) are arguments, never defaults (tree-hygiene 1).
"""
import argparse
import csv
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
sys.path.insert(0, os.path.join(ROOT, "tools_pc", "texpack"))
import content_scorer  # noqa: E402  -- _blur, _flatten, struct_scores, load_dims, load_van_cache

CELL = 320
LABEL = 24


def make_sheet(out, rel, pw, ph, cells):
    n = len(cells)
    sheet = Image.new("RGB", (n * CELL, CELL + LABEL), (30, 30, 30))
    dr = ImageDraw.Draw(sheet)
    for k, (lab, img) in enumerate(cells):
        tile = content_scorer._flatten(img).resize((CELL, CELL), Image.LANCZOS)
        sheet.paste(tile, (k * CELL, LABEL))
        dr.text((k * CELL + 4, 5), lab, fill=(255, 255, 255))
    sheet.save(out)


def load_join256(path):
    pairs = []
    for r in csv.DictReader(open(path, newline="")):
        pairs.append((r["pack_relpath"], int(r["texnum"])))
    return pairs


def load_amb(path):
    out = {}
    for r in csv.DictReader(open(path, newline="")):
        c = [int(t) for t in r["candidates"].split(";") if t]
        out[r["pack_relpath"]] = c
    return out


def render_cell(t, dims, van, region):
    """Dither-blurred vanilla render of texnum t, or None."""
    p = os.path.join(content_scorer.RENDER_DIR, "%04d.png" % t)
    if not os.path.exists(p):
        return None
    im = Image.open(p)
    return content_scorer._blur(im)


def cmd_selftest(a):
    import random
    pairs = load_join256(a.join256)
    amb = load_amb(a.ambiguity)
    eligible = [(rel, tn) for rel, tn in pairs if rel in amb]
    rng = random.Random(a.seed)
    sample = rng.sample(sorted(eligible), min(a.n, len(eligible)))
    all256 = set(tn for _r, tn in pairs)
    dims = content_scorer.load_dims(a.ci_csv, a.region)
    tns = sorted({t for rel, _t in sample for t in amb[rel]} | all256)
    van = content_scorer.load_van_cache(dims, tns, a.region)
    outdir = os.path.join(ROOT, "scratch", "join_review", "selftest")
    os.makedirs(outdir, exist_ok=True)
    man = []
    for i, (rel, true_tn) in enumerate(sample):
        pool = sorted(set(amb[rel]) | all256)
        scores = content_scorer.struct_scores(
            a.pack_root, rel, pool, dims, van, a.region)
        ranked = sorted(scores.items(), key=lambda kv: -kv[1])
        top5 = [t for t, _s in ranked[:5]]
        cells = [("PACK %s" % rel.rsplit("/", 1)[-1][:40],
                  Image.open(os.path.join(a.pack_root, rel.replace("/", os.sep))))]
        for (t, s) in ranked[:5]:
            c = render_cell(t, dims, van, a.region)
            if c is not None:
                cells.append(("tn %s sim %.4f" % (t, s), c))
        name = "st_%03d_%s.png" % (i, os.path.basename(rel)[:40])
        make_sheet(os.path.join(outdir, name), rel, 0, 0, cells)
        if true_tn in [t for t, _s in ranked]:
            trank = [t for t, _s in ranked].index(true_tn)
        else:
            trank = -1
        man.append([name, rel, true_tn, len(pool),
                    ";".join(map(str, top5)),
                    ";".join("%.4f" % s for _t, s in ranked[:5]),
                    int(true_tn in [t for t, _s in ranked]), trank])
    with open(os.path.join(outdir, "manifest.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["sheet", "pack_relpath", "true_tn", "pool_n", "top5",
                    "sims", "true_scored", "true_rank"])
        w.writerows(man)
    n5 = sum(1 for m in man if m[7] < 5)
    print("selftest: %d sheets in %s (true in top-5 for %d; pool = B3 + all "
          "256, seed %d)" % (len(man), outdir, n5, a.seed))


def cmd_queue(a):
    q = list(csv.DictReader(open(a.queue, newline="")))
    rep = {}
    for r in q:
        rep.setdefault(r["group_id"], r)   # first row = best member (rank order)
    ranked = {}
    for r in csv.DictReader(open(a.ranked, newline="")):
        ranked[r["pack_relpath"]] = r
    outdir = os.path.join(ROOT, "scratch", "join_review", "vsheets")
    os.makedirs(outdir, exist_ok=True)
    man = []
    n = 0
    for g in sorted(rep, key=lambda g: int(rep[g]["rank"])):
        r = rep[g]
        rk = ranked[r["pack_relpath"]]
        if not rk.get("all_tn;sim"):
            continue
        pairs_ = rk["all_tn;sim"].split(";")[:5]
        cells = [("PACK %s" % r["pack_relpath"].rsplit("/", 1)[-1][:40],
                  Image.open(os.path.join(a.pack_root,
                                          r["pack_relpath"].replace("/", os.sep))))]
        for p in pairs_:
            t, s = p.split(":")
            c = render_cell(int(t), None, None, None)
            if c is not None:
                cells.append(("tn %s sim %s" % (t, s), c))
        name = "vq_%04d_%s.png" % (n, r["sheet"].replace("sheet_", "")[:40])
        make_sheet(os.path.join(outdir, name), r["pack_relpath"], 0, 0, cells)
        man.append([name, g, r["rank"], r["group_size"], r["pack_relpath"]])
        n += 1
    with open(os.path.join(outdir, "manifest.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["sheet", "group_id", "rank", "group_size", "pack_relpath"])
        w.writerows(man)
    print("queue: %d group-representative sheets in %s" % (n, outdir))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("selftest")
    p.add_argument("pack_root")
    p.add_argument("--join256", default=os.path.join(ROOT, "scratch", "gehd_join_256.csv"))
    p.add_argument("--ambiguity", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    p.add_argument("--ci-csv", default=os.path.join(ROOT, "scratch", "rice_ci_fresh.csv"))
    p.add_argument("--region", default="ntsc-final")
    p.add_argument("--n", type=int, default=48)
    p.add_argument("--seed", type=int, default=20261010)
    p.set_defaults(fn=cmd_selftest)
    p = sub.add_parser("queue")
    p.add_argument("pack_root")
    p.add_argument("--queue", default=os.path.join(ROOT, "scratch", "join_review", "queue_prioritised.csv"))
    p.add_argument("--ranked", default=os.path.join(ROOT, "scratch", "join_ranked.csv"))
    p.set_defaults(fn=cmd_queue)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
