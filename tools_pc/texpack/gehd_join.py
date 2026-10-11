#!/usr/bin/env python3
"""gehd_join.py — join the community GoldenEye-007-HD pack onto the port's
texture numbers (texnums), and drive the pack builder.

Background / method (see docs/dev/TEXPACK-STATUS.md, findings D536/D537/D542):

* The pack ships PNGs named  GOLDENEYE#<crc>#<fmt>#<siz>[#<palcrc>]_{ciByRGBA,all}.png
  under  Areas/ Effects/ Objects/ UI/ Hacks/.  For colour-index (CI,
  fmt 2 / suffix _ciByRGBA) textures the leading <crc> is the GlideHQ/PD
  big-endian RiceCRC32 of the ROM's pool bytes — so a CI PNG can be joined
  to a ROM texnum EXACTLY against the rice census (scratch/rice_ci_fresh.csv).
  This is the ground-truth half (method `exact-crc`).

* Everything else (non-CI `_all` PNGs, and CI PNGs whose CRC does not appear
  in the ROM census) cannot be joined from any held byte domain (D540).  The
  only external signal left is *image content*.  A GE_TEXNUMDUMP+GE_TEXDUMP
  run writes every imported texture, named by texnum, as the GL upload sees
  it (scratch/b0/…_imgs); a pack PNG is downscaled to a dump's size and
  compared with a palette-invariant metric (normalised luminance
  correlation) to recover the texnum (method `structural`).

  **GE_TEXDUMP dumps the texture the GL upload receives, which is the pack
  image whenever a pack supplies that texnum.** A dump taken with
  `Video.TexturePack` set is therefore NOT vanilla ground truth, and any
  structural score against it is circular: 52 of the 346 dumps in
  `scratch/b0/` are byte-identical to the HD pack PNG, including all 45
  CRC-joined texnums that `precision` uses as its hold-out (D628).  Capture
  structural ground truth with `Video.TexturePack` EMPTY, or score against
  the python-decoded vanilla renders that `content_scorer.py` uses (D624) —
  those need no game run at all.  The `structural`/`precision` subcommands
  here are only as good as the dumps handed to them.

Subcommands:
    index    <packroot> <out.csv>                 enumerate every pack PNG
    ci       <packroot> <romci.csv> <out.csv>     the exact CI join (truth)
    precision <packroot> <romci.csv> <dumps...>   score the structural metric
                                                   against the exact-CRC hold-out
    structural <packroot> <romci.csv> <level09dir> <frontenddir> <out.csv>
                                                   structural matches (non-CI / non-exact)

Intermediate CSVs land in scratch/.  The committed joined table is
tools_pc/texpack/gehd_join.csv — the 256 exact-CRC rows only (see the
builder gehd_build.py).

No third-party pack images are ever copied into the repo tree.
"""
import os, sys, csv, glob, struct, argparse, collections

import numpy as np
from PIL import Image


# ---------------------------------------------------------------- pack index
# folder -> 2-digit level stage flag (B1, TEXPACK-STATUS).  Areas fold by
# mission number; Effects/Objects/UI are global (front end / model pool);
# Hacks is excluded from the join entirely.
FOLDER_STAGES = {
    "Areas/Mission 01 - Dam": "33",
    "Areas/Mission 02 - Facility": "34",
    "Areas/Mission 03 - Runway": "35",
    "Areas/Mission 04 - Surface": "36",
    "Areas/Mission 05 - Bunker": "09",   # 27 = Bunker2 boss twin (same seg family)
    "Areas/Mission 06 - Silo": "20",
    "Areas/Mission 07 - Frigate": "26",
    "Areas/Mission 10 - Statue": "22",
    "Areas/Mission 11 - Archives": "24",
    "Areas/Mission 12 - Streets": "29",
    "Areas/Mission 13 - Depot": "30",
    "Areas/Mission 14 - Train": "25",
    "Areas/Mission 15 - Jungle": "37",
    "Areas/Mission 17 - Caverns": "39",
    "Areas/Mission 19 - Aztec": "28",
}
GLOBAL_FOLDERS = ("Effects", "Objects", "UI")


def classify_folder(rel):
    """rel path (no drive, slashes) -> ('hacks'|'areas'|'global', stage_or_None)."""
    top = rel.split("/")[0]
    if top == "Hacks":
        return ("hacks", None)
    if top == "Areas":
        for name, st in FOLDER_STAGES.items():
            if rel.startswith(name + "/"):
                return ("areas", st)
        return ("areas", None)
    if top in GLOBAL_FOLDERS:
        return ("global", None)
    return ("unknown", None)


def parse_pack_filename(b):
    """'GOLDENEYE#<crc>#<fmt>#<siz>[#<pal>]_<sfx>.png' -> dict or None."""
    u = b.upper()
    if not u.startswith("GOLDENEYE#"):
        return None
    is_ci = u.endswith("_CIByRGBA.PNG") or u.endswith("_CIBYRGBA.PNG")
    is_all = u.endswith("_ALL.PNG")
    if not (is_ci or is_all):
        return None
    core = u[: -len("_CIBYRGBA.PNG")] if is_ci else u[: -len("_ALL.PNG")]
    parts = core.split("#")            # GOLDENEYE crc fmt siz [pal]
    if len(parts) < 4:
        return None
    d = {"crc": parts[1].lower(), "fmt": parts[2], "siz": parts[3],
         "pal": (parts[4].lower() if len(parts) > 4 else ""),
         "is_ci": is_ci, "is_all": is_all}
    return d


def enumerate_pack(packroot):
    """Yield one dict per pack PNG: rel, folder, kind, stage, crc, fmt, siz,
    pal, is_ci, is_all, pw, ph."""
    out = []
    pngs = glob.glob(os.path.join(packroot, "**", "GOLDENEYE#*.png"), recursive=True)
    for p in pngs:
        rel = os.path.relpath(p, packroot).replace(os.sep, "/")
        meta = parse_pack_filename(os.path.basename(p))
        if meta is None:
            continue
        kind, stage = classify_folder(rel)
        pw = ph = 0
        try:
            with Image.open(p) as im:
                pw, ph = im.size
        except Exception:
            pass
        meta.update(rel=rel, folder=os.path.dirname(rel), kind=kind, stage=stage,
                    pw=pw, ph=ph)
        out.append(meta)
    out.sort(key=lambda m: m["rel"])
    return out


def cmd_nonci(a):
    """D636: the exact non-CI join. A pack `_all` PNG whose crc#fmt#siz equals
    a ROM texture's RiceCRC32 (rice_nonci.py census: big-endian riceCRC32_hq
    over the alt-row-swapped pool bytes) IS that texture's replacement - the
    key an emulator looks it up by. Writes final gehd_join.csv rows (flat
    scope); identical-key duplicates in several folders keep the first path."""
    bykey = collections.defaultdict(list)
    for r in csv.DictReader(open(a.romnonci, newline="")):
        bykey["%s#%s#%s" % (r["crc"].lower(), r["fmt"], r["siz"])].append(int(r["texnum"]))
    claimed = {}
    for m in enumerate_pack(a.packroot):
        if m["is_ci"] or m["rel"].startswith("Hacks/"):
            continue
        key = "%s#%s#%s" % (m["crc"], m["fmt"], m["siz"])
        for t in bykey.get(key, []):
            claimed.setdefault(t, []).append(m["rel"])
    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["pack_relpath", "texnum", "stage", "method", "confidence", "notes"])
    for t in sorted(claimed):
        rels = sorted(claimed[t])
        note = "" if len(rels) == 1 else "%d same-key pack copies" % len(rels)
        w.writerow([rels[0], t, "", "exact-crc-nonci", "single", note])
    out.close()
    print("exact non-CI join: %d texnums -> %s" % (len(claimed), a.out))


def load_romci(csvpath):
    """rice census -> {crc#2#siz: [(texnum, palcrc, w, h), ...]} plus
    {texnum: (crc, palcrc, w, h, fmt, siz)}."""
    bykey = collections.defaultdict(list)
    bytn = {}
    for r in csv.DictReader(open(csvpath, newline="")):
        key = r["crc"].lower() + "#2#" + r["siz"]
        t = (int(r["texnum"]), r["palcrc"].lower(), int(r["w"]), int(r["h"]))
        bykey[key].append(t)
        bytn[int(r["texnum"])] = (r["crc"].lower(), r["palcrc"].lower(),
                                  int(r["w"]), int(r["h"]), "2", r["siz"])
    return bykey, bytn


# ------------------------------------------------------- runtime-dump reader
def read_rgba(path):
    """GE1 .rgba dump: b'GE1\\n<w> <h>\\n' + RGBA8 bytes. -> (W,H, np HxWx4)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:3] != b"GE1":
        raise ValueError("not a GE1 dump: %s" % path)
    i = data.index(b"\n", 3)
    i = data.index(b"\n", i + 1)
    hdr = data[4:i + 1].decode("ascii", "replace")
    # hdr like '32 32\n'
    w, h = [int(x) for x in hdr.split()]
    px = data[i + 1:]
    a = np.frombuffer(px[: w * h * 4], np.uint8).reshape(h, w, 4)
    return w, h, a


def read_ppm(path):
    """P6 -> (W,H, np HxWx3)."""
    with open(path, "rb") as f:
        data = f.read()
    # parse header tokens
    toks, i = [], 0
    need = 3
    while len(toks) < need:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] != b"\n":
                i += 1
            continue
        j = i
        while not data[j:j + 1].isspace() and j < len(data):
            j += 1
        toks.append(int(data[i:j]))
        i = j
    i += 1  # single whitespace after maxval
    w, h = toks[0], toks[1]
    a = np.frombuffer(data[i:i + w * h * 3], np.uint8).reshape(h, w, 3)
    return w, h, a


def load_scene(dumpdir):
    """texnum -> (w, h, rgba HxWx4) for every .rgba in a GE_TEXDUMP dir."""
    scene = {}
    for f in sorted(os.listdir(dumpdir)):
        if not f.endswith(".rgba") or not f[0].isdigit():
            continue
        tn = int(f.split(".")[0])
        try:
            w, h, a = read_rgba(os.path.join(dumpdir, f))
            scene[tn] = (w, h, a)
        except Exception as e:
            print("  (skip %s: %s)" % (f, e), file=sys.stderr)
    return scene


# ------------------------------------------------------------- structural NCC
def to_lum_lum(rgba):
    """HxWx4 uint8 -> HxW float luminance in 0..255 (Rec.709-ish)."""
    r = rgba[:, :, 0].astype(np.float32)
    g = rgba[:, :, 1].astype(np.float32)
    b = rgba[:, :, 2].astype(np.float32)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def coarse_lum_pil(img, cap=256):
    """HxWx4 (or x3) uint8 -> a PIL 'L' image, the expensive LANCZOS downscale
    to a `cap`-px intermediate done ONCE per pack.  All structural targets are
    small (N64 res), so everything smaller is a cheap BILINEAR step from this
    coarse image (lum_to_target) — caching it here is the whole speed win over
    re-running the big-LANCZOS per target size."""
    im = Image.fromarray(img, "RGBA" if img.shape[2] == 4 else "RGB").convert("L")
    w, h = im.size
    longest = max(w, h)
    if longest > cap:
        f = cap / float(longest)
        im = im.resize((max(1, int(w * f)), max(1, int(h * f))), Image.LANCZOS)
    return im


def lum_to_target(coarse_pil, tw, th):
    """cheap per-target resize of the capped coarse image -> float32 2-D."""
    return np.asarray(coarse_pil.resize((tw, th), Image.BILINEAR), dtype=np.float32)


def ncc(a, b):
    """Normalised cross-correlation of two equal-shape 2-D arrays, in [-1,1]."""
    x = a - a.mean()
    y = b - b.mean()
    da = np.sqrt((x * x).sum())
    db = np.sqrt((y * y).sum())
    if da == 0 or db == 0:
        return 0.0
    return float((x * y).sum() / (da * db))


def load_level_census(csvpath):
    """flag -> set(texnum) from the level bg census."""
    c = collections.defaultdict(set)
    for r in csv.DictReader(open(csvpath, newline="")):
        try:
            c[r["level_flag"]].add(int(r["texnum"]))
        except (ValueError, KeyError):
            pass
    return c


def load_model_census(csvpath):
    """set(texnum) from the global model census (model display lists)."""
    s = set()
    for r in csv.DictReader(open(csvpath, newline="")):
        try:
            s.add(int(r["texnum"]))
        except (ValueError, KeyError):
            pass
    return s


class Scene:
    """Precomputed structural candidate pool across one or more dump scenes.
    Candidate luminance arrays are computed once; per-query work is only
    downscaling the pack to the *distinct* target dims plus cheap NCCs (the
    dims-cache is what makes this tractable over hundreds of candidates)."""

    def __init__(self, *scenedicts):
        self.cands = []  # (texnum, w, h, lum2d)
        self.bydims = collections.defaultdict(list)  # (w,h)->[(texnum,lum)]
        for sc in scenedicts:
            for tn, (w, h, a) in sc.items():
                if w <= 0 or h <= 0:
                    continue
                lum = to_lum_lum(a)
                self.cands.append((tn, w, h, lum))
                self.bydims[(w, h)].append((tn, lum))

    def scores(self, pw, ph, plum):
        """Rank candidate texnums by NCC against `plum` (the pack image's HxW
        float luminance).  An HD pack image is an integer upscale of the ROM
        texture it replaces -- measured 4x-128x over the 256 CRC-joined pairs,
        32x/64x dominating (D620, D628) -- so a candidate qualifies when its
        dump dims are `pw/k x ph/k` for one common factor, i.e. when it has
        the *same aspect ratio* and is no larger than the pack image.  Scoring
        happens at the candidate's (small) resolution: the pack is LANCZOS-
        downscaled once into a coarse intermediate, then BILINEAR-resized per
        distinct target dims.

        The aspect-ratio test is what keeps the shape class honest: a 256x96
        glyph *strip* must never be scored against a 64x32 glyph (it was, under
        an earlier loose-ratio gate, and produced a confident wrong match on
        texnum 83).  An exact-dims-only gate would do that too, but it also
        throws away every true match -- the pack never replaces a texture at
        the ROM's own size -- so it silently scores nothing.  See D628.

        Returns [(texnum, score)] sorted desc (may be empty)."""
        if pw <= 0 or ph <= 0:
            return []
        coarse = None
        out = []
        for (cw, ch), cands in self.bydims.items():
            if cw > pw or ch > ph:
                continue
            if cw * ph != ch * pw:          # aspect mismatch -> different shape
                continue
            if coarse is None:
                coarse = Image.fromarray(
                    np.clip(plum, 0, 255).astype(np.uint8), "L")
                cw0, ch0 = coarse.size
                if max(cw0, ch0) > 256:
                    f = 256.0 / max(cw0, ch0)
                    coarse = coarse.resize(
                        (max(1, int(cw0 * f)), max(1, int(ch0 * f))),
                        Image.LANCZOS)
            q = lum_to_target(coarse, cw, ch)
            for (tn, lum) in cands:
                out.append((tn, ncc(q, lum)))
        out.sort(key=lambda t: -t[1])
        return out


def open_pack_rgba(p):
    with Image.open(p) as im:
        im = im.convert("RGBA")
        return np.asarray(im, dtype=np.uint8)


# ------------------------------------------------------------------ commands
def cmd_index(a):
    rows = enumerate_pack(a.packroot)
    with open(a.out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["rel", "folder", "kind", "stage", "crc", "fmt", "siz",
                    "pal", "is_ci", "is_all", "pw", "ph"])
        for m in rows:
            w.writerow([m["rel"], m["folder"], m["kind"], m["stage"] or "",
                        m["crc"], m["fmt"], m["siz"], m["pal"],
                        int(m["is_ci"]), int(m["is_all"]), m["pw"], m["ph"]])
    c = collections.Counter(m["kind"] for m in rows)
    print("enumerated %d pack PNGs -> %s" % (len(rows), a.out))
    print("  by kind: %s" % dict(c))


def cmd_ci(a):
    """The exact CI join: pack CI PNGs whose crc#2#siz is in the ROM census.
    Writes pack_relpath,texnum,method,confidence,variants,rompal."""
    bykey, bytn = load_romci(a.romci)
    rows = enumerate_pack(a.packroot)
    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["pack_relpath", "texnum", "method", "confidence",
                "variants", "rompal", "romw", "romh"])
    nmatch = 0
    seenkey = set()
    for m in rows:
        if not m["is_ci"]:
            continue
        key = m["crc"] + "#2#" + m["siz"]
        if key not in bykey:
            continue
        hits = bykey[key]
        if key in seenkey:
            # duplicate variant of an already-joined key (palette variant)
            t = hits[0][0]
            w.writerow([m["rel"], t, "exact-crc", "variant", len(bykey[key]),
                        hits[0][1], hits[0][2], hits[0][3]])
            continue
        seenkey.add(key)
        for t, pal, rw, rh in hits:
            nmatch += 1
            conf = "single" if len(bykey[key]) == 1 else "multi%d" % len(bykey[key])
            w.writerow([m["rel"], t, "exact-crc", conf, len(bykey[key]),
                        pal, rw, rh])
    out.close()
    print("exact-CI join: %d (pack_png, texnum) rows -> %s" % (nmatch, a.out))


def cmd_precision(a):
    """Score the structural metric against the exact-CRC hold-out: for every
    matched CI texnum that has a runtime dump, treat its (single) pack PNG as
    the query and check the dump of the SAME texnum ranks #1 among the whole
    scene (Bunker1 union front end)."""
    bykey, bytn = load_romci(a.romci)
    _s = {}
    for d in a.dumps:
        _s.update(load_scene(d))
    scene = Scene(_s)
    scenet = set(_s)
    print("scene candidates: %d texnums" % len(scene.cands))

    # build hold-out: (pack_png, correct_texnum) for exact-matched CI PNGs
    rows = enumerate_pack(a.packroot)
    ho = []
    for m in rows:
        if not m["is_ci"]:
            continue
        key = m["crc"] + "#2#" + m["siz"]
        if key not in bykey:
            continue
        for t, pal, rw, rh in bykey[key]:
            if t in scenet:
                ho.append((m["rel"], t))
    # dedupe by texnum, keep one query png (prefer fewest variants)
    bytn = {}
    for rel, t in ho:
        bytn.setdefault(t, rel)
    ho = sorted(bytn.items())
    print("hold-out (exact-CI texnums with a dump): %d" % len(ho))

    hits = 0
    detail = []
    for tn, rel in ho:
        p = os.path.join(a.packroot, rel.replace("/", os.sep))
        try:
            pr = open_pack_rgba(p)
        except Exception:
            continue
        rank = scene.scores(pr.shape[1], pr.shape[0], to_lum_lum(pr))
        order = [r[0] for r in rank]
        if tn not in order:
            detail.append((tn, rel, -1, 0.0, 0.0, []))
            continue
        pos = order.index(tn)
        top = rank[:5]
        margin = rank[pos][1] - (rank[pos + 1][1] if pos + 1 < len(rank) else -1.0)
        if pos == 0:
            hits += 1
        detail.append((tn, rel, pos, rank[pos][1], margin,
                       [(r[0], round(r[1], 3)) for r in top]))
    print("rank-1 precision: %d/%d = %.1f%%" %
          (hits, len(ho), 100.0 * hits / max(1, len(ho))))
    # margin distribution (top1 - top2) for the rank-1 correct set
    ms = sorted(d[4] for d in detail if d[2] == 0)
    if ms:
        import statistics
        print("margin(top1-top2) dist over %d rank-1 hits: min=%.3f med=%.3f max=%.3f" %
              (len(ms), ms[0], statistics.median(ms), ms[-1]))
        nbucket = collections.Counter()
        for m in ms:
            nbucket[min(9, int(m * 10))] += 1   # 0.0-0.1 .. 0.8-0.9, 9=>0.9
        print("  margin buckets (0.1 wide):", dict(sorted(nbucket.items())))
    # distribution
    posdist = collections.Counter(min(d[2], 99) for d in detail)
    print("rank distribution:", dict(sorted(posdist.items())))
    print("  (99 = correct texnum not a candidate / no dump match)")
    det = a.out if a.out else os.path.join(os.path.dirname(__file__), "..", "..",
                                            "scratch", "precision_detail.csv")
    det = os.path.abspath(det)
    with open(det, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["texnum", "rel", "rank", "score", "margin", "top5"])
        for d in detail:
            w.writerow([d[0], d[1], d[2], d[3], d[4], ";".join(
                "%d:%.3f" % (t, s) for t, s in d[5])])
    # show the misses for inspection
    print("\nrank-1 misses / out-of-cand:")
    for d in detail:
        if d[2] != 0:
            print("  tn=%-5d rank=%-3d score=%.3f top5=%s  %s" %
                  (d[0], d[2], d[3], d[5], d[1]))
    print("\nlowest-margin rank-1 hits (fragile):")
    frag = sorted([d for d in detail if d[2] == 0], key=lambda d: d[4])[:8]
    for d in frag:
        print("  tn=%-5d score=%.3f margin=%.3f top5=%s  %s" %
              (d[0], d[3], d[4], d[5], d[1]))


# ---- multiprocessing state (set per-worker by _struct_init) --------------
_W = {}


def _struct_init(scene, level_census, model_pool, exact_tns, packroot,
                 margin, minscore, highmargin):
    _W["scene"] = scene
    _W["lc"] = level_census
    _W["mp"] = model_pool
    _W["ex"] = exact_tns
    _W["pr"] = packroot
    _W["margin"] = margin
    _W["mins"] = minscore
    _W["high"] = highmargin


def _struct_worker(task):
    """task = (rel, kind, stage).  Returns a result dict (or None).  The level
    guard and thresholds are recorded so the caller can re-filter after
    tuning, without re-scoring."""
    rel, kind, stage = task
    try:
        pr = open_pack_rgba(os.path.join(_W["pr"], rel.replace("/", os.sep)))
    except Exception:
        return None
    rank = _W["scene"].scores(pr.shape[1], pr.shape[0], to_lum_lum(pr))
    if not rank:
        return None
    best, s1 = rank[0][0], rank[0][1]
    s2 = rank[1][1] if len(rank) > 1 else -1.0
    margin = s1 - s2
    in_level = int(kind != "areas" or not stage
                   or best in _W["lc"].get(stage, set()) or best in _W["mp"])
    return {"rel": rel, "kind": kind, "stage": stage or "", "top1": best,
            "margin": margin, "s1": s1, "in_level": in_level,
            "is_exact": best in _W["ex"],
            "top5": ["%d:%.3f" % (r[0], r[1]) for r in rank[:5]]}


def cmd_structural(a):
    """Structural (runtime-dump NCC) matches for the non-exact, non-CI PNGs.
    Scores every in-scope pack PNG against the union of the supplied dump
    scenes (parallelised); writes the confident matches to <out> and the full
    ranking to <out>.all.csv.  Guards: top-1 beats top-2 by >= --margin AND
    top1 >= --minscore; Areas-folder PNGs must land on a texnum their level
    actually draws (level bg census or the global model pool) so a Dam image
    can't silently take a texnum Dam never uses."""
    bykey, bytn = load_romci(a.romci)
    _s = load_scene(a.level09)
    _s.update(load_scene(a.frontend))
    scene = Scene(_s)
    print("structural scene candidates: %d texnums" % len(scene.cands))
    level_census = load_level_census(a.levelcensus)
    model_pool = load_model_census(a.modelcensus)
    rows = enumerate_pack(a.packroot)
    exact_tns = set()
    pack_ci_keys = set(m["crc"] + "#2#" + m["siz"] for m in rows if m["is_ci"])
    for k in bykey:
        if k in pack_ci_keys:
            exact_tns.update(t[0] for t in bykey[k])
    tasks = [(m["rel"], m["kind"], m["stage"])
             for m in rows if m["kind"] in ("areas", "global")]
    print("scoring %d in-scope packs (ex Hacks) ..." % len(tasks))

    initargs = (scene, level_census, model_pool, exact_tns, a.packroot,
                a.margin, a.minscore, a.highmargin)
    results = []
    try:
        import concurrent.futures as cf
        ncpu = max(1, (os.cpu_count() or 2) - 1)
        with cf.ProcessPoolExecutor(max_workers=ncpu, initializer=_struct_init,
                                    initargs=initargs) as ex:
            futs = [ex.submit(_struct_worker, t) for t in tasks]
            done = 0
            for fu in cf.as_completed(futs):
                r = fu.result()
                if r:
                    results.append(r)
                done += 1
                if done % 200 == 0:
                    print("  ...%d/%d" % (done, len(tasks)),
                          file=sys.stderr, flush=True)
    except Exception as e:
        print("  (pool failed: %s; scoring serially)" % e, file=sys.stderr)
        _struct_init(*initargs)
        for i, t in enumerate(tasks):
            r = _struct_worker(t)
            if r:
                results.append(r)
            if i and i % 200 == 0:
                print("  ...serial %d/%d" % (i, len(tasks)),
                      file=sys.stderr, flush=True)
    results.sort(key=lambda r: r["rel"])

    # full ranking
    wa = open(a.out + ".all.csv", "w", newline="")
    wa_r = csv.writer(wa)
    wa_r.writerow(["pack_relpath", "kind", "stage", "top1", "margin",
                   "top1score", "in_level", "is_exact"])
    for r in results:
        wa_r.writerow([r["rel"], r["kind"], r["stage"], r["top1"],
                       round(r["margin"], 4), round(r["s1"], 4),
                       r["in_level"], int(r["is_exact"])])
    wa.close()

    # filtered matches
    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["pack_relpath", "kind", "stage", "method", "texnum",
                "margin", "top1score", "confidence", "candidates"])
    n = 0
    for r in results:
        if r["is_exact"]:
            continue
        if r["margin"] < a.margin or r["s1"] < a.minscore:
            continue
        if r["kind"] == "areas" and r["stage"] and not r["in_level"]:
            continue
        conf = "high" if r["margin"] >= a.highmargin else "med"
        w.writerow([r["rel"], r["kind"], r["stage"], "structural",
                    r["top1"], round(r["margin"], 4), round(r["s1"], 4),
                    conf, ";".join(r["top5"])])
        n += 1
    out.close()
    print("structural matches emitted: %d -> %s" % (n, a.out))
    print("full ranking (%d) -> %s.all.csv" % (len(results), a.out))
    # quick distribution for the doc
    import statistics
    gm = [r for r in results if not r["is_exact"]]
    if gm:
        hi = [r for r in gm if r["margin"] >= 0.20 and r["s1"] >= 0.55]
        hil = [r for r in hi if r["in_level"]]
        print("  non-exact in-scope: %d; margin>=0.20&s1>=0.55: %d; +level-guard: %d"
              % (len(gm), len(hi), len(hil)))


def cmd_assemble(a):
    """Merge the exact-CRC and structural match tables into the final
    scratch/gehd_join.csv, resolving collisions so no texnum receives two
    images at the same scope (flat, or <stage>).  Exact-CRC matches always
    win over structural; among same-scope rivals the higher margin/score
    survives and the losers are logged to <out>.collisions.csv.

    Scope rule: an Areas-folder match is level-scoped (<stage>/NNNN.png); a
    global (Effects/UI/Objects) or exact-CRC match is flat (NNNN.png).
    A structural match whose texnum is also drawn in only that one level is
    still emitted level-scoped (safer: a wrong structural pick only affects
    one level, and the loader's per-level override is the point of it).
    """
    ci = list(csv.DictReader(open(a.ci, newline="")))
    st = list(csv.DictReader(open(a.structural, newline="")))

    # (scope_key, texnum) -> chosen row + rivals.  scope_key = 'flat' or stage.
    chosen = {}     # (scope,texnum) -> dict
    collisions = []

    def consider(row, scope, method, score, rel, conf):
        key = (scope, int(row["texnum"]))
        cand = {"rel": rel, "texnum": key[1], "scope": scope, "stage":
                ("" if scope == "flat" else scope), "method": method,
                "confidence": conf, "score": score,
                "notes": row.get("notes", "")}
        cur = chosen.get(key)
        if cur is None:
            chosen[key] = cand
            return
        # higher score wins; on tie, exact-crc preferred, then method
        def rank(c):
            return (1 if c["method"] in ("exact-crc", "exact-crc+pal") else 0,
                    c["score"])
        if rank(cand) > rank(cur):
            collisions.append({**cur, "winner": rel})
            chosen[key] = cand
        else:
            collisions.append({**cand, "winner": cur["rel"]})

    # 1) exact-CRC (whole-texture identity) -> flat.  No pre-dedup: the
    # (scope,texnum) key in consider() handles both a palette-variant
    # duplicate (two pack PNGs, one texnum -> one wins, other logged) and a
    # fan-out (one pack PNG -> two identical texnums -> both get the file).
    # For a palette-variant duplicate the score encodes whether the pack's
    # own palcrc equals the ROM palcrc, so the colour-true variant wins the
    # tie (this is the one case where the palette-CRC domain actually matches).
    for r in ci:
        rel = r["pack_relpath"]
        palmatch = parse_pack_filename(os.path.basename(rel))
        palmatch = bool(palmatch and palmatch["pal"]
                        and palmatch["pal"] == (r.get("rompal", "").lower()))
        if palmatch:
            # the pack's own palcrc equals the ROM palcrc: the colour-true
            # variant of a palette-variant duplicate -> exact-crc+pal
            consider(r, "flat", "exact-crc+pal",
                       2.0, rel, "high")
        else:
            consider(r, "flat", "exact-crc",
                       1.0, rel, r.get("confidence", "single"))
    # 2) structural
    for r in st:
        scope = r["stage"] if r["kind"] == "areas" else "flat"
        score = float(r.get("margin", "0") or 0)
        consider(r, scope, "structural", score,
                 r["pack_relpath"], r.get("confidence", ""))

    # emit
    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["pack_relpath", "texnum", "stage", "method", "confidence",
                "notes"])
    byscope = collections.defaultdict(int)
    for (scope, tn), c in sorted(chosen.items(), key=lambda kv: (kv[1]["scope"] == "flat" and 0 or 1, int(kv[0][1]))):
        w.writerow([c["rel"], c["texnum"], c["stage"], c["method"],
                    c["confidence"], c["notes"]])
        byscope["flat" if scope == "flat" else scope] += 1
    out.close()
    co = open(a.out + ".collisions.csv", "w", newline="")
    wc = csv.writer(co)
    wc.writerow(["lost_rel", "texnum", "stage", "method", "winner_rel"])
    for c in sorted(collisions, key=lambda c: (c["stage"] or "", c["texnum"])):
        wc.writerow([c["rel"], c["texnum"], c["stage"], c["method"],
                     c["winner"]])
    co.close()
    nflat = sum(1 for (s, _) in chosen if s == "flat")
    novrr = sum(1 for (s, _) in chosen if s != "flat")
    print("assembled %d emissions (%d flat + %d per-level) -> %s" %
          (len(chosen), nflat, novrr, a.out))
    print("  collisions resolved: %d -> %s.collisions.csv" %
          (len(collisions), a.out))
    if collisions:
        cc = collections.Counter((c["texnum"], c["stage"]) for c in collisions)
        print("  by (texnum,scope): " + ", ".join(
            "%s/%s x%d" % (t, s or "flat", n) for (t, s), n in sorted(cc.items(), key=lambda x: -x[1])[:20]))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def add_idx(sp):
        sp.add_argument("packroot")
        sp.add_argument("out")

    def add_root(sp):
        sp.add_argument("packroot")

    add_idx(sub.add_parser("index"))
    sp = sub.add_parser("ci"); add_root(sp); sp.add_argument("romci"); sp.add_argument("out")
    sp = sub.add_parser("precision")
    sp.add_argument("packroot"); sp.add_argument("romci")
    sp.add_argument("dumps", nargs="+"); sp.add_argument("--out", default=None)
    sp = sub.add_parser("structural"); add_root(sp)
    sp.add_argument("romci"); sp.add_argument("level09"); sp.add_argument("frontend")
    sp.add_argument("levelcensus"); sp.add_argument("modelcensus")
    sp.add_argument("--margin", type=float, default=0.20)
    sp.add_argument("--highmargin", type=float, default=0.35)
    sp.add_argument("--minscore", type=float, default=0.55)
    sp.add_argument("out")
    sp = sub.add_parser("nonci"); add_root(sp); sp.add_argument("romnonci"); sp.add_argument("out")
    sp = sub.add_parser("assemble")
    sp.add_argument("ci"); sp.add_argument("structural"); sp.add_argument("out")

    a = ap.parse_args()
    {"index": cmd_index, "ci": cmd_ci, "precision": cmd_precision,
     "structural": cmd_structural, "assemble": cmd_assemble,
     "nonci": cmd_nonci}[a.cmd](a)


if __name__ == "__main__":
    main()
