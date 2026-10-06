#!/usr/bin/env python3
"""B3 (ROADMAP #100, docs/dev/TEXPACK-PLAN.md): candidates-per-PNG
ambiguity report for the external-signal join.

For every in-scope pack PNG (the 1491 `_all` + 553 `ciByRGBA` files, i.e.
all except the two malformed ones) the candidate set is:

    (level bg set ∪ global model set ∪ sprite-bank set)  -  CI-joined texnums

  * level bg set  -- `scratch/level_texnum_census.csv` (bg room GDL G_NOOP
    texnums for the level(s) the PNG's pack folder maps to, `folder_level_map`
    below);
  * global model set -- `scratch/model_texnum_census.csv` (model-seg G_NOOP
    texnums; a model segs into every level that instantiates it, so it is
    not level-scoped);
  * sprite-bank set -- the union of the B0 `GE_TEXNUMDUMP` logs
    (`scratch/b0/texnumd_frontend.log` + `texnumd_level09.log`; the
    texnums registered via texLoad in the front end + one combat level);
  * CI-joined texnums -- `scratch/rice_ci_fresh.csv` texnums that already
    have a pack PNG (the 256-imported set, D536).

A candidate must also pass the two geometric filters of plan B3:
  (a) class match -- a `ciByRGBA` PNG may only join a CI (zlib) texnum,
      an `_all` PNG a non-CI texnum;
  (b) dims envelope -- the PNG is a consistent 2x-128x upscale of the
      vanilla image in BOTH axes (D540 observed 4x-128x on the joined
      pairs; 2x is kept as slack, 128x the observed max).

Emit `scratch/join_ambiguity.csv` (one row per PNG: folder, level scope,
n_cand, the candidate texnums) plus a console summary: the
candidates-per-PNG distribution, median, straggler count (0 candidates or
>20 = needs the content scorer / human review), and the plan's gate:

    median <= ~3  and <10% stragglers  ->  B4 auto path (argmax)
    median <= ~10                       ->  B4 content scorer required
    else                                ->  B5 human-in-loop only

Usage: python tools_pc/texpack/ambiguity_report.py <pack_root> [out.csv]
       <pack_root> = the GOLDENEYE pack dir (contains Areas/, Objects/,
       UI/, Effects/, Hacks/ + ge007.tdb).  Needs PIL for PNG dims.
"""
import csv
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# B1: pack folder -> -level_XX flag(s) (port/src/main.c kSoloLevels +
# src/game/bg.c levelinfotable). Effects/UI/Hacks -> GLOBAL sprite-bank /
# model scope (B0), not a level.
FOLDER_LEVEL = {
    "Areas/Mission 01 - Dam":       ["33"],
    "Areas/Mission 02 - Facility":  ["34"],
    "Areas/Mission 03 - Runway":    ["35"],
    "Areas/Mission 04 - Surface":   ["36", "43"],
    "Areas/Mission 05 - Bunker":    ["09", "27"],
    "Areas/Mission 06 - Silo":      ["20"],
    "Areas/Mission 07 - Frigate":   ["26"],
    "Areas/Mission 10 - Statue":    ["22"],
    "Areas/Mission 11 - Archives":  ["24"],
    "Areas/Mission 12 - Streets":   ["29"],
    "Areas/Mission 13 - Depot":     ["30"],
    "Areas/Mission 14 - Train":     ["25"],
    "Areas/Mission 15 - Jungle":    ["37"],
    "Areas/Mission 17 - Caverns":   ["39"],
    "Areas/Mission 19 - Aztec":     ["28"],
}
GLOBAL_PREFIXES = ("Effects/", "UI/", "Objects/", "Hacks/")

# D540-learned: the pack's upscale factors are powers of two (32x/64x
# dominate the 257 joined pairs; 4/8/16/128 occur too). A candidate must
# match EXACTLY at one of these, both axes.
POW2_SCALES = (4, 8, 16, 32, 64, 128)
STRAGGLER_MAX = 20


def load_pools():
    level_tn = {}
    for r in csv.DictReader(open(os.path.join(ROOT, "scratch", "level_texnum_census.csv"))):
        level_tn.setdefault(r["level_flag"], set()).add(int(r["texnum"]))
    model_tn = set()
    for r in csv.DictReader(open(os.path.join(ROOT, "scratch", "model_texnum_census.csv"))):
        if r["in_imagelist"] == "1":
            model_tn.add(int(r["texnum"]))
    dump_tn = set()
    for log in ("scratch/b0/texnumd_frontend.log", "scratch/b0/texnumd_level09.log"):
        p = os.path.join(ROOT, log)
        if not os.path.exists(p):
            continue
        for ln in open(p):
            f = ln.split()
            if len(f) == 2:
                try:
                    dump_tn.add(int(f[1].split("=")[1]))
                except ValueError:
                    pass
    ci = {}
    ci_crc = {}
    p = os.path.join(ROOT, "scratch", "rice_ci_fresh.csv")
    if os.path.exists(p):
        for r in csv.DictReader(open(p)):
            ci[int(r["texnum"])] = (int(r["w"]), int(r["h"]))
            ci_crc[int(r["texnum"])] = r["crc"].upper()
    return level_tn, model_tn, dump_tn, ci, ci_crc


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    pack = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "scratch", "join_ambiguity.csv")
    from PIL import Image
    level_tn, model_tn, dump_tn, ci, ci_crc = load_pools()
    # joined = texnums that ALREADY HAVE a pack PNG: the pack key's CRC
    # field is the RiceCRC32 of the vanilla pool bytes (D536's 3-field
    # crc#lods#siz join; 251/555 CI joined in GoldenEye-007-HD).
    pack_keys = set()
    for _root, _dirs, _files in os.walk(pack):
        for _fn in _files:
            parts = _fn.split("#")
            if len(parts) >= 4:
                pack_keys.add(parts[1].upper())
    joined = {tn for tn, crc in ci_crc.items() if crc in pack_keys}
    print("joined (pack PNG exists for texnum): %d" % len(joined))

    # vanilla texnum -> (w, h): CI dims from the rice census, non-CI dims
    # from the image-list entries (texheader.parse; the level/model census
    # w/h columns only carry the CI-dumped ones).
    dims = {tn: (w, h) for tn, (w, h) in ci.items()}
    need = set()
    for r in csv.DictReader(open(os.path.join(ROOT, "scratch", "level_texnum_census.csv"))):
        tn = int(r["texnum"])
        if r["w"] and r["h"]:
            dims[tn] = (int(r["w"]), int(r["h"]))
        else:
            need.add(tn)
    for r in csv.DictReader(open(os.path.join(ROOT, "scratch", "model_texnum_census.csv"))):
        need.add(int(r["texnum"]))
    need -= set(dims)
    if need:
        sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
        import texheader
        rom, th_rows = texheader.load("ntsc-final")
        n = 0
        for tn in sorted(need):
            if tn >= len(th_rows) or th_rows[tn][1] < 5:
                continue
            p = texheader.parse(rom[th_rows[tn][0]:th_rows[tn][0] + th_rows[tn][1]])
            if not p["zlib"] and p.get("width") and p.get("height"):
                dims[tn] = (p["width"], p["height"])
                n += 1
        print("dims: %d CI (rice) + %d non-CI (image list) of %d pool texnums" % (
            len(ci), n, len(need)))

    n_png = n_unscoped = 0
    cands_per = []
    stragglers = []
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "folder", "flags", "class", "pw", "ph",
                    "n_cand", "candidates"])
        for root, _dirs, files in os.walk(pack):
            for fn in sorted(files):
                if not fn.lower().endswith(".png") or fn.startswith("thumb"):
                    continue
                rel = os.path.relpath(os.path.join(root, fn), pack)
                posix_rel = rel.replace(os.sep, "/")
                folder = posix_rel.rsplit("/", 1)[0]
                is_ci = fn.endswith("_ciByRGBA.png")
                flags = FOLDER_LEVEL.get(folder)
                if flags is None and not folder.startswith(GLOBAL_PREFIXES):
                    n_unscoped += 1
                    continue
                n_png += 1
                scope = "global" if flags is None else ",".join(flags)
                # plan B3 pools: level-scoped PNGs -> level bg set +
                # sprite bank; global folders -> sprite bank + model pool.
                pool = set(dump_tn)
                if flags is None:
                    pool |= model_tn
                else:
                    for fl in flags:
                        pool |= level_tn.get(fl, set())
                pool -= joined
                pw, ph = Image.open(os.path.join(root, fn)).size
                hits = []
                for tn in sorted(pool):
                    d = dims.get(tn)
                    if d is None:
                        continue
                    vw, vh = d[0], d[1]
                    if not vw or not vh:
                        continue
                    cand_ci = (tn in ci)
                    if cand_ci != is_ci:
                        continue
                    if not any(pw == s * vw and ph == s * vh for s in POW2_SCALES):
                        continue
                    hits.append(tn)
                cands_per.append(len(hits))
                if len(hits) == 0 or len(hits) > STRAGGLER_MAX:
                    stragglers.append((posix_rel, scope, len(hits)))
                w.writerow([posix_rel, folder, scope, "ci" if is_ci else "all",
                            pw, ph, len(hits), ";".join(map(str, hits))])
    import statistics
    med = statistics.median(cands_per) if cands_per else 0
    zero = cands_per.count(0)
    print("PNGs scored: %d (unscoped folders skipped: %d)" % (n_png, n_unscoped))
    print("candidates/PNG: median=%s  p90=%s  max=%s  zero-cand=%d" % (
        med,
        sorted(cands_per)[int(0.9 * (len(cands_per) - 1))] if cands_per else 0,
        max(cands_per) if cands_per else 0, zero))
    print("stragglers (0 or >%d candidates): %d (%.1f%%)" % (
        STRAGGLER_MAX, len(stragglers),
        100.0 * len(stragglers) / n_png if n_png else 0.0))
    for rel, scope, n in stragglers[:40]:
        print("  straggler %3d  [%s]  %s" % (n, scope, rel))
    if med <= 3 and 100.0 * len(stragglers) / max(1, n_png) < 10:
        gate = "B3 gate: MEDIAN <= 3 and <10% stragglers -> B4 AUTO path"
    elif med <= 10:
        gate = "B3 gate: median <= 10 -> B4 CONTENT SCORER required"
    else:
        gate = "B3 gate: median > 10 -> B5 HUMAN-IN-LOOP only"
    print(gate)
    print("wrote %s" % out)


if __name__ == "__main__":
    main()
