#!/usr/bin/env python3
"""Task A (texpack brief 2, 2026-10-10): prioritised review queue for the
vision/human pass over the 1341-sheet vision-pending set.

The existing queue (scratch/join_review/answers.csv) is in filename order,
which spends human attention on noise.  This tool re-orders it so the first
~150 *decisions* buy the most visible HD, and collapses decisions that are
really the same decision (same perceptual hash of the HD image AND identical
candidate pool -> one decision covers every group member).

Ordering signals (all computable from the pack PNG alone plus the censuses --
the texnum is what we are finding, so it never appears as an input):

  1. level        -- folder -> stage via FOLDER_STAGES in gehd_join.py (B1 /
                     D623, 241/244 containment).  Areas ordered by testing
                     frequency: Dam, Facility, Runway, Surface, Bunker,
                     Statue, Archives, Streets, Depot, Train, Jungle, then
                     the rest; Effects/Objects (global) after the Areas
                     folders; UI last.
  2. area         -- log10 of the pack image's own pixel area (pw*ph, the
                     B3 ambiguity report): favours wall/floor/prop art over
                     small sprites.
  3. draw weight  -- median (not max) draws/rooms over the top-5 structural
                     candidates, from scratch/level_texnum_census.csv
                     (texnum,draws,rooms) with scratch/model_texnum_census.csv
                     (texnum,count) as fallback.  A PNG whose plausible
                     answers are all drawn twice in one room is worth less.
  4. structure    -- luminance std-dev + high-frequency energy (variance of
                     L - blur(L)) of the HD image: flat / near-uniform
                     images (smoke puffs, glows, gradients) are low-value
                     and unreliable to score, so they sort to the back.

Within a level the order is the weighted composite
    s = 0.45*area_n + 0.35*draw_n + 0.20*structure_n
(min-max normalised over the in-scope queue).  Ranks are per *group*: every
member of a collapsed group carries the group's rank, so the first 150 rank
slots == 150 human decisions.

Out-of-scope (marked, not queued):
  * the 180 queue sheets whose pack PNG already has an exact-CRC answer in
    the committed 256-row join table (its texnum is settled and -- per
    brief 2 settled #1 -- the 256 taken texnums are never offered as
    candidates, so the structural top-1 there is wrong by construction);
  * the UI/Letters queue sheets: D622 finding 5 -- UI/Letters (208) and
    UI/Ammo (19) are the in-exe font/glyph art, never registered at
    texLoad, "stay out of plan"; the 454 zero-candidate UI PNGs (D623)
    never entered the queue at all.

Outputs (all under scratch/, gitignored):
  scratch/join_review/queue_prioritised.csv
      rank,pack_relpath,sheet,group_id,group_size,level,why
      (answers.csv-compatible: the sheet<->pack_relpath mapping is
       unchanged, so content_scorer.py apply still consumes answers.csv;
       fill 'choice' down the queue in rank order)
  scratch/join_review/queue_out_of_scope.csv
      pack_relpath,reason   (settled-exact-crc | ui-inex-font-art)
  scratch/join_review/queue_prioritised_summary.txt
      the counts the brief asks for, plus which signals actually separate.

Machine paths (the pack root) are arguments, never defaults (tree-hygiene
rule 1).  No pack art is copied into the repo tree.
"""
import argparse
import csv
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc", "texpack"))
import gehd_join  # noqa: E402  -- FOLDER_STAGES (B1/D623), the single source

# Areas order by testing frequency (brief 2): index into this list, then
# "rest" Areas, then the global folders, then UI.
AREA_ORDER = ["Areas/Mission 01 - Dam", "Areas/Mission 02 - Facility",
              "Areas/Mission 03 - Runway", "Areas/Mission 04 - Surface",
              "Areas/Mission 05 - Bunker", "Areas/Mission 10 - Statue",
              "Areas/Mission 11 - Archives", "Areas/Mission 12 - Streets",
              "Areas/Mission 13 - Depot", "Areas/Mission 14 - Train",
              "Areas/Mission 15 - Jungle"]
W_AREA, W_DRAW, W_STR = 0.45, 0.35, 0.20


def stage_of(folder):
    """folder (full pack dir) -> (level_order, level_label).  Stages come from
    FOLDER_STAGES in gehd_join.py, not retyped here; classify on the TOP
    element for the global folders (subdirs like Effects/Explosion)."""
    top = folder.split("/")[0]
    if folder in AREA_ORDER:
        return AREA_ORDER.index(folder), "area:%s" % gehd_join.FOLDER_STAGES[folder]
    if folder in gehd_join.FOLDER_STAGES:
        return len(AREA_ORDER), "area:%s" % gehd_join.FOLDER_STAGES[folder]
    if top in ("Effects", "Objects"):
        return len(AREA_ORDER) + 1, "global:%s" % top
    if top == "UI":
        return len(AREA_ORDER) + 2, "ui"
    return len(AREA_ORDER) + 3, "unknown:%s" % folder


def dhash(im, size=8):
    """Perceptual dHash: resize to (size+1)xsize luminance, 1 left < 2 right,
    size*size bits -> hex string."""
    g = im.convert("L").resize((size + 1, size), Image.LANCZOS)
    a = np.asarray(g, dtype=np.uint16)
    bits = (a[:, 1:] > a[:, :-1]).ravel()
    return "".join("%02x" % v for v in (
        bits.reshape(-1, 8).dot(1 << np.arange(7, -1, -1)).astype(np.uint64)))


def structure(im):
    """Luminance std-dev (0..~80) and high-frequency energy (var of
    L - 3px blur).  Flat images score ~0 on both."""
    l = np.asarray(im.convert("L"), dtype=np.float32)
    b = np.asarray(im.convert("L").filter(ImageFilter.GaussianBlur(3)),
                   dtype=np.float32)
    return float(l.std()), float((l - b).var() ** 0.5)


def norm(vals):
    v = np.asarray(vals, dtype=np.float64)
    lo, hi = v.min(), v.max()
    if hi <= lo:
        return np.zeros_like(v)
    return (v - lo) / (hi - lo)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pack_root")
    ap.add_argument("--answers", default=os.path.join(ROOT, "scratch", "join_review", "answers.csv"))
    ap.add_argument("--ranked", default=os.path.join(ROOT, "scratch", "join_ranked.csv"))
    ap.add_argument("--ambiguity", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    ap.add_argument("--join256", required=True,
                    help="the committed 256-row exact-CRC join CSV "
                         "(tools_pc/texpack/gehd_join.csv on feat/texpack-join)")
    ap.add_argument("--level-census", default=os.path.join(ROOT, "scratch", "level_texnum_census.csv"))
    ap.add_argument("--model-census", default=os.path.join(ROOT, "scratch", "model_texnum_census.csv"))
    ap.add_argument("--out", default=os.path.join(ROOT, "scratch", "join_review", "queue_prioritised.csv"))
    a = ap.parse_args()

    amb = {}
    for r in csv.DictReader(open(a.ambiguity, newline="")):
        amb[r["pack_relpath"]] = r
    ranked = {}
    for r in csv.DictReader(open(a.ranked, newline="")):
        ranked[r["pack_relpath"]] = r
    taken = set()
    for r in csv.DictReader(open(a.join256, newline="")):
        taken.add(r["pack_relpath"])
    draw = {}
    for r in csv.DictReader(open(a.level_census, newline="")):
        draw[int(r["texnum"])] = (int(r["draws"] or 0), int(r["rooms"] or 0))
    model_count = {}
    for r in csv.DictReader(open(a.model_census, newline="")):
        model_count[int(r["texnum"])] = int(r["count"] or 0)

    ans = list(csv.DictReader(open(a.answers, newline="")))
    n_start = len(ans)

    rows, oos = [], []
    for r in ans:
        rel = r["pack_relpath"]
        if rel in taken:
            oos.append([rel, "settled-exact-crc"])
            continue
        if rel.startswith("Hacks/"):
            oos.append([rel, "hacks-fan-art (B1/D623 'ex-Hacks': Hacks is excluded "
                             "from the join; community mod content, not vanilla art)"])
            continue
        if rel.startswith("UI/Letters/") or rel.startswith("UI/Ammo/"):
            oos.append([rel, "ui-inex-font-art (D622: in-exe font/glyph art, "
                             "never registered at texLoad, out of plan)"])
            continue
        ar = amb[rel]
        rows.append((r, rel))

    # per-row signals
    sigs = []
    for r, rel in rows:
        im = Image.open(os.path.join(a.pack_root, rel.replace("/", os.sep)))
        area = float(im.size[0] * im.size[1])
        st, hf = structure(im)
        top5 = [int(t) for t in ranked[rel]["top5"].split(";") if t]
        dw_d, dw_r = [], []
        for t in top5:
            if t in draw:
                dw_d.append(draw[t][0]); dw_r.append(draw[t][1])
            elif t in model_count:
                dw_d.append(model_count[t]); dw_r.append(0)
        dw = (float(np.median(dw_d)) if dw_d else 0.0,
              float(np.median(dw_r)) if dw_r else 0.0)
        sigs.append(dict(rel=rel, sheet=r["sheet"],
                         folder=os.path.dirname(rel),
                         phash=dhash(im),
                         pool=tuple(sorted(amb[rel]["candidates"].split(";"))),
                         area=area, loga=float(np.log10(area)),
                         dw=dw[0] + dw[1], dw_draws=dw[0], dw_rooms=dw[1],
                         st=st, hf=hf,
                         score=None))
    for v in (norm([s["loga"] for s in sigs]), norm([s["dw"] for s in sigs]),
              norm([(s["st"] + s["hf"]) for s in sigs])):
        pass
    an = norm([s["loga"] for s in sigs])
    dn = norm([s["dw"] for s in sigs])
    sn = norm([(s["st"] + s["hf"]) for s in sigs])
    for s, A, D, S in zip(sigs, an, dn, sn):
        s["score"] = W_AREA * A + W_DRAW * D + W_STR * S
        s["an"], s["dn"], s["sn"] = A, D, S

    # groups: identical perceptual hash AND identical candidate pool
    groups = {}
    for s in sigs:
        groups.setdefault((s["phash"], s["pool"]), []).append(s)
    gl = []
    for (ph, pool), mem in groups.items():
        best = max(mem, key=lambda s: (s["score"], -s["loga"]))
        o, lab = stage_of(best["folder"])
        gl.append(dict(ph=ph, pool=pool, mem=mem, best=best, order=o, lab=lab))
    gl.sort(key=lambda g: (g["order"], -g["best"]["score"]))
    for rank, g in enumerate(gl, 1):
        g["rank"] = rank

    # emit the per-sheet queue (members share the group rank)
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["rank", "pack_relpath", "sheet", "group_id", "group_size",
                    "level", "why"])
        for g in gl:
            for s in sorted(g["mem"], key=lambda s: s["rel"]):
                gidx = gl.index(g)
                why = ("ord=%02d a=%.1e dw=%.1f str=%.2f s=%.2f "
                       "n_cand=%d top1=%s" % (
                           g["order"], s["area"], s["dw"], s["st"] + s["hf"],
                           s["score"], len(s["pool"]),
                           ranked[s["rel"]]["top1"]))
                w.writerow([g["rank"], s["rel"], s["sheet"], "G%04d" % gidx,
                            len(g["mem"]), g["lab"], why])
    with open(os.path.join(os.path.dirname(a.out), "queue_out_of_scope.csv"),
              "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "reason"])
        w.writerows(oos)

    # summary: the counts + signal-separation measurement
    n_groups = len(gl)
    covered = {}
    for g in gl[:150]:
        for s in g["mem"]:
            covered[s["rel"]] = True
    by_level = {}
    for g in gl:
        by_level.setdefault(g["lab"], [0, 0])
        by_level[g["lab"]][0] += 1
        by_level[g["lab"]][1] += len(g["mem"])
    big = sum(1 for g in gl if len(g["mem"]) > 1)
    collapsed = sum(len(g["mem"]) - 1 for g in gl)
    multi = [g for g in gl if len(g["mem"]) > 1]
    order_keys = sorted(set(g["order"] for g in gl))

    def spearman(x, y):
        x = np.asarray(x, float); y = np.asarray(y, float)
        rx = np.argsort(np.argsort(x)).astype(float)
        ry = np.argsort(np.argsort(y)).astype(float)
        if x.std() == 0 or y.std() == 0:
            return float("nan")
        return float(np.corrcoef(rx, ry)[0, 1])
    # within-level signal separation: correlate each normalised signal with
    # the within-level (score-based) order, pooled over levels; 1 = the
    # signal IS the within-level order, 0 = it does not separate
    sep = {}
    for k in ("an", "dn", "sn"):
        xs, ys = [], []
        for o in order_keys:
            gg = [g for g in gl if g["order"] == o]
            if len(gg) < 5:
                continue
            xs += [g["best"][k] for g in gg]
            ys += [g["best"]["score"] for g in gg]
        sep[k] = spearman(xs, ys)

    lines = []
    lines.append("queue_prioritised summary (brief 2, task A)")
    lines.append("queue start (answers.csv sheets):        %d" % n_start)
    lines.append("out-of-scope:                            %d" % len(oos))
    for reason, c in _count(oos):
        lines.append("  - %s: %d" % (reason, c))
    lines.append("in-scope sheets:                         %d" % len(sigs))
    lines.append("groups (phash x identical candidate pool): %d" % n_groups)
    lines.append("  groups with >1 member:                 %d" % big)
    lines.append("  sheets collapsed into their group:     %d" % collapsed)
    lines.append("  -> the human job size:                 %d decisions" % n_groups)
    lines.append("first 150 group ranks cover               %d sheets" % len(covered))
    lines.append("")
    lines.append("groups by level (groups / sheets):")
    for o in order_keys:
        labs = sorted(set(g["lab"] for g in gl if g["order"] == o))
        ng = sum(by_level[l][0] for l in labs)
        ns = sum(by_level[l][1] for l in labs)
        lines.append("  ord %02d %-14s %3d groups / %4d sheets" % (o, ",".join(labs), ng, ns))
    lines.append("")
    lines.append("within-level signal separation (Spearman of each normalised "
                 "signal vs the within-level score, pooled; 1 = the signal IS "
                 "the within-level order, 0 = does not separate):")
    for k, name in (("an", "area"), ("dn", "draw weight"), ("sn", "structure")):
        lines.append("  %-12s rho = %.2f   (weights: area %.2f / draw %.2f / "
                     "structure %.2f)" % (name, sep[k], W_AREA, W_DRAW, W_STR))
    lines.append("")
    lines.append("largest groups:")
    for g in sorted(multi, key=lambda g: -len(g["mem"]))[:12]:
        lines.append("  G%04d x%-4d rank %-4d %s" % (
            gl.index(g), len(g["mem"]), g["rank"],
            g["mem"][0]["rel"][:70]))
    txt = "\n".join(lines) + "\n"
    with open(os.path.join(os.path.dirname(a.out),
                           "queue_prioritised_summary.txt"), "w") as f:
        f.write(txt)
    print(txt)
    print("wrote %s (%d sheet rows)" % (a.out, len(sigs)))


def _count(oos):
    from collections import Counter
    return Counter(r[1].split(" (")[0] for r in oos).most_common()


if __name__ == "__main__":
    main()
