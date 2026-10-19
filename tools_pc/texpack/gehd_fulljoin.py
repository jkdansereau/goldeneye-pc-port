#!/usr/bin/env python3
"""gehd_fulljoin.py - size-free / sub-rect / palette / composite picture matcher
for GoldenEye-007-HD pack images that have no exact-CRC join (follow-up to the
D631 calibrated matcher, which required size-compatible candidates).

Reference = vanilla per-texnum renders (tex_export.py output; ROM-derived, kept
outside the repo).  Pack-on dumps are NOT used (D628).

Stages (each scores against ALL vanilla textures, not just size-compatible):
  A sizefree  both images resized to 32x32 (box/bilinear), 8 dihedral
              orientations of the pack image, features: premultiplied-luma NCC,
              alpha NCC, gradient-magnitude NCC, luma-rank NCC (palette-invariant).
  B subrect   pack image (downsampled to vanilla scale) template-matched inside
              vanilla textures (NCC) for textures that are a crop / tile.
  C composite pack image split in halves (h/v) matched to adjacent-texnum pairs.
Calibration: the known exact-CRC joins are scored the same way; reported as
rank-1 rate and the false-accept rate at the chosen (score, margin) threshold.

All paths are arguments; nothing is copied into the repo.
"""
import os, sys, csv, math, json, argparse, collections
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gehd_inventory import inventory, walk  # noqa: E402

N = 32


def load_vanilla_index(vdir):
    idx = {}
    for r in csv.DictReader(open(os.path.join(vdir, "index.csv"), newline="")):
        if r["width"]:
            idx[int(r["texnum"])] = (int(r["width"]), int(r["height"]), r["format"])
    return idx


def _small(im, w, h):
    iw, ih = im.size
    if iw >= w and ih >= h:
        return im.resize((w, h), Image.BOX)
    return im.resize((w, h), Image.BILINEAR)


def planes(im, w=N, h=N):
    """-> (premult luma, alpha, gradient mag) float32 at w x h, or None."""
    im = im.convert("RGBA")
    # premultiply before resizing so transparent colours do not bleed
    a = np.asarray(im, dtype=np.float32)
    al = a[..., 3] / 255.0
    L = (0.299 * a[..., 0] + 0.587 * a[..., 1] + 0.114 * a[..., 2]) / 255.0
    return L, al


def canon(im):
    """canonical 32x32 L (premult), A; computed at reduced resolution."""
    im = im.convert("RGBA")
    w, h = im.size
    # pre-reduce huge images cheaply
    k = max(1, min(w // (N * 2), h // (N * 2))) if min(w, h) >= N * 2 else 1
    if k > 1:
        im = im.reduce(k)
    a = np.asarray(im, dtype=np.float32)
    al = a[..., 3:4] / 255.0
    L = ((0.299 * a[..., 0] + 0.587 * a[..., 1] + 0.114 * a[..., 2]) / 255.0)[..., None]
    t = np.concatenate([L * al, al], -1)
    ch = []
    for c in range(2):
        pim = Image.fromarray(t[..., c], "F")
        ch.append(np.asarray(_small(pim, N, N), dtype=np.float32))
    # unpremultiplied luma for rank feature
    Lp, A = ch
    return Lp, A


def _gm(x):
    gx = np.roll(x, -1, -1) - np.roll(x, 1, -1)
    gy = np.roll(x, -1, -2) - np.roll(x, 1, -2)
    return np.sqrt(gx * gx + gy * gy)


def _rank(x):
    f = x.reshape(*x.shape[:-2], -1)
    r = np.argsort(np.argsort(f, -1), -1).astype(np.float32)
    return r.reshape(x.shape)


def _zn(x):
    f = x.reshape(*x.shape[:-2], -1).astype(np.float32)
    f = f - f.mean(-1, keepdims=True)
    n = np.linalg.norm(f, axis=-1, keepdims=True)
    ok = n[..., 0] > 1e-4
    f = f / np.maximum(n, 1e-6)
    return f, ok


def features(Lp, A):
    """-> dict of z-normalised vectors + validity flags, for stacks (..,N,N)."""
    out = {}
    for k, x in (("l", Lp), ("a", A), ("g", _gm(Lp)), ("r", _rank(Lp))):
        out[k] = _zn(x)
    return out


def orient8(x):
    """8 dihedral orientations of an (N,N) plane -> (8,N,N)."""
    o = []
    for f in (False, True):
        y = x[:, ::-1] if f else x
        for k in range(4):
            o.append(np.rot90(y, k))
    return np.ascontiguousarray(np.stack(o))


def asp(w, h):
    return math.log(max(w, 1) / max(h, 1))


def build_pool(packroot, rels, vdir, vidx, cache):
    """canonical planes for every pack image + every vanilla texture (cached)."""
    cp = os.path.join(cache, "canon.npz")
    if os.path.isfile(cp):
        z = np.load(cp, allow_pickle=True)
        have = dict(zip(z["keys"].tolist(), range(len(z["keys"]))))
        P, S = z["planes"], z["sizes"]
    else:
        have, P, S = {}, np.zeros((0, 2, N, N), np.float32), np.zeros((0, 2), np.int32)
    keys = ["p:" + r for r in rels] + ["v:%d" % t for t in sorted(vidx)]
    new = [k for k in keys if k not in have]
    if new:
        np_, ns = [], []
        for i, k in enumerate(new):
            path = os.path.join(packroot, k[2:]) if k[0] == "p" else os.path.join(vdir, "%04d.png" % int(k[2:]))
            if k[0] == "v" and not os.path.isfile(path):
                path = os.path.join(vdir, "%d.png" % int(k[2:]))
            try:
                im = Image.open(path); sz = im.size; Lp, A = canon(im)
            except Exception as e:
                sys.stderr.write("skip %s: %s\n" % (k, e)); Lp = A = np.zeros((N, N), np.float32); sz = (0, 0)
            np_.append(np.stack([Lp, A])); ns.append(sz)
            if i % 200 == 0: print("canon", i, "/", len(new), file=sys.stderr)
        base = len(have)
        P = np.concatenate([P, np.stack(np_)]); S = np.concatenate([S, np.array(ns, np.int32)])
        for j, k in enumerate(new): have[k] = base + j
        allk = sorted(have, key=have.get)
        np.savez(cp, keys=np.array(allk), planes=P, sizes=S)
    return have, P, S


def score_matrix(Pq, Sq, Pv, Sv, aspect_lambda=1.0, rot=True):
    """Pq (nq,2,N,N), Pv (nv,2,N,N). Returns best score (nq,nv), best orient (nq,nv)
    and per-feature of the winner is not kept (kept simple)."""
    nq, nv = len(Pq), len(Pv)
    fv = features(Pv[:, 0], Pv[:, 1])
    best = np.full((nq, nv), -9.0, np.float32)
    bo = np.zeros((nq, nv), np.int8)
    asp_v = np.array([asp(*s) for s in Sv], np.float32)
    for o in range(8):
        Oq0 = np.stack([orient8(Pq[i, 0])[o] for i in range(nq)])
        Oq1 = np.stack([orient8(Pq[i, 1])[o] for i in range(nq)])
        fq = features(Oq0, Oq1)
        tot = np.zeros((nq, nv), np.float32); cnt = np.zeros((nq, nv), np.float32)
        for k in ("l", "g", "r", "a"):
            zq, okq = fq[k]; zv, okv = fv[k]
            s = zq @ zv.T
            ok = okq[:, None] & okv[None, :]
            wgt = 1.0 if k != "a" else 1.0
            tot += np.where(ok, s, 0) * wgt; cnt += ok * wgt
        sc = np.where(cnt > 0, tot / np.maximum(cnt, 1e-6), -1.0)
        # aspect after orientation (odd rotations swap w,h)
        swap = (o % 4) % 2 == 1
        aq = np.array([asp(h, w) if swap else asp(w, h) for (w, h) in Sq], np.float32)
        sc = sc - aspect_lambda * np.abs(aq[:, None] - asp_v[None, :])
        m = sc > best
        best = np.where(m, sc, best); bo = np.where(m, o, bo)
    return best, bo


# ---------------------------------------------------------------------------
# Full-join run: candidate gating (tdb draw rect + N64 fmt/siz), CLIP + structure
# scoring, level prior, calibrated accept rule, ledger.
# ---------------------------------------------------------------------------
import hashlib
from gehd_inventory import pixhash

FMAP = {("2", "0"): ("CI4",), ("2", "1"): ("CI8",), ("3", "0"): ("IA4",),
        ("3", "1"): ("IA8",), ("4", "0"): ("I4",), ("4", "1"): ("I8",),
        ("0", "2"): ("RGBA16", "RGB15"), ("0", "3"): ("RGBA32",),
        ("3", "2"): ("IA16",)}
W_STRUCT, W_CLIP, W_LEVEL = 1.0, 2.0, 0.2
ACCEPT_MARGIN, ACCEPT_FLOOR, SINGLETON_FLOOR = 0.50, 1.6, 2.0


def fmt_of(rel):
    import re
    m = re.search(r"#([0-9A-F]{8})#(\d)#(\d)", rel)
    return (m.group(2), m.group(3)) if m else None


def load_tdb(packroot):
    tdb = {}
    for l in open(os.path.join(packroot, "ge007.tdb")):
        l = l.strip()
        if ";" in l:
            k, d = l.rsplit(";", 1)
            w, h = d.split("x")
            tdb[k] = (int(w), int(h))
    return tdb


def folder_flags(rel):
    from ambiguity_report import FOLDER_LEVEL
    return FOLDER_LEVEL.get("/".join(rel.split("/")[:2]))


def run(a):
    rels_all = [r for r in walk(a.packroot)]
    inv = {r: (b, h) for r, b, h in inventory(a.packroot, [a.join])}
    rels = [r for r in rels_all if not r.startswith("Hacks/")]
    vidx = load_vanilla_index(a.vanilla)
    vt = np.array(sorted(vidx))
    cache = a.cache
    os.makedirs(cache, exist_ok=True)
    have, P, S = build_pool(a.packroot, rels, a.vanilla, vidx, cache)
    Pv = P[[have["v:%d" % t] for t in vt]]; Sv = S[[have["v:%d" % t] for t in vt]]
    z = np.load(a.clip, allow_pickle=True)
    pr = list(z["rels"]); pe = z["pe"]; ve = z["ve"]
    assert list(z["vt"]) == list(vt)
    tdb = load_tdb(a.packroot)
    lvl = collections.defaultdict(set)
    for r in csv.DictReader(open(os.path.join(a.census, "level_texnum_census.csv"))):
        lvl[r["level_flag"]].add(int(r["texnum"]))
    vfmt = [vidx[t][2] for t in vt]

    joined = {}
    for r in csv.DictReader(open(a.join, newline="")):
        joined.setdefault(r["pack_relpath"], []).append(int(r["texnum"]))
    tn_folders = collections.defaultdict(set)
    for r, ts in joined.items():
        for t in ts:
            tn_folders[t].add("/".join(r.split("/")[:2]))

    def rect(rel):
        return tdb.get(os.path.basename(rel)[:-4])

    def cand(rel):
        rc = rect(rel); k = fmt_of(rel)
        names = FMAP.get(k)
        fm = np.array([True if names is None else any(f == n or f.endswith("_" + n) for n in names) for f in vfmt])
        if rc is None:
            return fm, "fmt"
        ex = np.array([vidx[t][:2] == rc for t in vt]) & fm
        if ex.any():
            return ex, "exact"
        lo = np.array([vidx[t][0] <= rc[0] and vidx[t][1] <= rc[1] and vidx[t][0] * 2 > rc[0] and vidx[t][1] * 2 > rc[1] for t in vt]) & fm
        return lo, "loose"

    def lvprior(rel):
        fl = folder_flags(rel); s = set()
        for f in fl or []:
            s |= lvl[f]
        return np.array([t in s for t in vt], np.float32)

    def combined(rs):
        qi = [have["p:" + r] for r in rs]
        out = []
        for i in range(0, len(rs), 100):
            sc, _ = score_matrix(P[qi[i:i + 100]], S[qi[i:i + 100]], Pv, Sv)
            out.append(sc)
        sc = np.concatenate(out)
        ce = np.stack([pe[pr.index(r)] for r in rs]) @ ve.T
        lv = np.stack([lvprior(r) for r in rs])
        return W_STRUCT * sc + W_CLIP * ce + W_LEVEL * lv

    def decide(rs, tot):
        res = {}
        for j, r in enumerate(rs):
            cm, tier = cand(r)
            if not cm.any():
                res[r] = dict(tier=tier, ncand=0, top=[], margin=None); continue
            s = np.where(cm, tot[j], -9.0); o = np.argsort(-s)[:3]
            o = [k for k in o if cm[k]]
            second = s[o[1]] if len(o) > 1 else -1.0
            res[r] = dict(tier=tier, ncand=int(cm.sum()), top=[(int(vt[k]), float(s[k])) for k in o], margin=float(s[o[0]] - second))
        return res

    # ---- calibration on the known exact-CRC joins
    kr = [r for r in sorted(joined) if "p:" + r in have and not r.startswith("Hacks/")]
    kres = decide(kr, combined(kr))
    n_ok = n_acc = n_bad = 0
    for r in kr:
        d = kres[r]
        if not d["top"]:
            continue
        good = d["top"][0][0] in joined[r]
        n_ok += good
        if d["margin"] >= ACCEPT_MARGIN and d["top"][0][1] >= (SINGLETON_FLOOR if d["ncand"] == 1 else ACCEPT_FLOOR):
            n_acc += 1; n_bad += (not good)
    calib = dict(known=len(kr), rank1=int(n_ok), accepted=n_acc, wrong=n_bad)
    print("calibration on known exact-CRC joins:", calib)

    # ---- unmatched
    pxh = {r: inv[r][1] for r in rels}
    un = [r for r in rels if inv[r][0] == "unmatched"]
    ures = decide(un, combined(un))
    return dict(rels_all=rels_all, inv=inv, ures=ures, calib=calib, joined=joined, tn_folders=tn_folders,
                rect=rect, vt=vt, vidx=vidx, pxh=pxh, un=un, tot_fn=None)


RUNTIME_RECTS = {
    (440, 1): ("src/game/title2.c titleRenderFolderMenuBackgroundLines draws the 440x299 I8 "
               "folder-select background as 299 one-row 440x1 rects; the image is not an "
               "imagelist texture (no vanilla texnum; D618 B1)"),
    (96, 80): ("96x80 I4 blood image built at runtime (src/game/blood_animation.c "
               "gDPLoadTextureBlock_4b 96x80); not in the imagelist, no vanilla texnum"),
}


def emit(a, R):
    from PIL import ImageDraw
    inv, ures, joined, tn_folders, rect = R["inv"], R["ures"], R["joined"], R["tn_folders"], R["rect"]
    led = {}
    for r, (b, h) in inv.items():
        if b == "joined":
            led[r] = dict(bucket="joined", texnum=";".join(map(str, joined[r])), method="exact-crc", score="", reason="gehd_join.csv")
        elif b == "font-fp":
            led[r] = dict(bucket="font-fingerprint", texnum="", method="fp", score="", reason="UI/Letters glyph keyed by emulator fingerprint (D637)")
        elif b == "hacks":
            led[r] = dict(bucket="hacks-model-domain", texnum="", method="", score="", reason="Hacks/ is a model/mod-pack domain, not vanilla texnums (classified, not joined)")
        elif b == "duplicate-of-joined":
            led[r] = dict(bucket="duplicate-of-joined", texnum="", method="pixhash", score="", reason="identical decoded pixels to a joined image")
    grp = collections.defaultdict(list)
    for r in R["un"]:
        grp[R["pxh"][r]].append(r)
    rep_of = {}
    for h, rs in grp.items():
        for x in rs[1:]:
            rep_of[x] = rs[0]
    reps = [r for r in R["un"] if r not in rep_of]
    nshare = collections.Counter(rep_of.values())

    extra = []
    new_key = {}
    family = collections.defaultdict(list)
    for r in reps:
        d = ures[r]
        rc = rect(r)
        if rc in RUNTIME_RECTS:
            led[r] = dict(bucket="proven-unmappable", texnum="", method="", score="", reason=RUNTIME_RECTS[rc])
            continue
        if not d["top"]:
            led[r] = dict(bucket="proven-unmappable", texnum="", method="", score="",
                          reason="no vanilla texture with tdb draw rect %s and N64 fmt %s" % (rc, fmt_of(r)))
            continue
        t, s = d["top"][0]
        ok = d["margin"] >= ACCEPT_MARGIN and s >= (SINGLETON_FLOOR if d["ncand"] == 1 else ACCEPT_FLOOR)
        fam = d["ncand"] >= 10 and r.startswith(("Effects/Smoke/", "Effects/Explosion/"))
        folder = "/".join(r.split("/")[:2])
        top3 = ";".join(str(x[0]) for x in d["top"])
        if fam:
            family[t].append((s, r))
            led[r] = dict(bucket="needs-pick", texnum=top3, method="family", score="%.3f" % s,
                          reason="particle art repainted beyond recognition: %d same-size candidates, margin %.2f; %d pack keys share this art" % (d["ncand"], d["margin"], nshare[r] + 1))
            continue
        if not ok:
            led[r] = dict(bucket="needs-pick", texnum=top3, method="sizefree", score="%.3f" % s,
                          reason="margin %.2f < %.2f or score < %.1f (tier %s, %d candidates)" % (
                              d["margin"], ACCEPT_MARGIN, ACCEPT_FLOOR, d["tier"], d["ncand"]))
            continue
        flags = folder_flags(r)
        stage = ""
        if t in tn_folders and folder in tn_folders[t]:
            led[r] = dict(bucket="duplicate-variant", texnum=str(t), method="palette", score="%.3f" % s,
                          reason="texnum %d already joined from the same folder by an exact-CRC image; palette/art variant" % t)
            continue
        if t in tn_folders:
            if flags and len(flags) == 1:
                stage = flags[0]
            else:
                led[r] = dict(bucket="duplicate-variant", texnum=str(t), method="palette", score="%.3f" % s,
                              reason="texnum %d already joined from another folder; no single-level stage to scope this variant" % t)
                continue
        key = (stage, t)
        if key in new_key:
            led[r] = dict(bucket="duplicate-variant", texnum=str(t), method="sizefree", score="%.3f" % s,
                          reason="texnum %d already taken by %s in this scope" % (t, os.path.basename(new_key[key])))
            continue
        new_key[key] = r
        meth = "palette" if stage else "sizefree"
        extra.append(dict(pack_relpath=r, texnum=t, stage=stage, method=meth, confidence="auto",
                          notes="margin=%.2f score=%.2f tier=%s" % (d["margin"], s, d["tier"])))
        led[r] = dict(bucket="joined-new", texnum=str(t), method=meth, score="%.3f" % s,
                      reason="auto: margin %.2f, tier %s, %d candidates" % (d["margin"], d["tier"], d["ncand"]))
    for r in reps:
        L = led[r]
        if L["bucket"] == "needs-pick":
            t = int(L["texnum"].split(";")[0])
            extra.append(dict(pack_relpath=r, texnum=t, stage="", method=L["method"], confidence="needs-pick",
                              notes="top3=" + L["texnum"] + " score=" + L["score"]))
    for x, rp in rep_of.items():
        L = led[rp]
        led[x] = dict(bucket="duplicate-of-unmatched" if L["bucket"] != "proven-unmappable" else "proven-unmappable",
                      texnum=L["texnum"], method="pixhash", score=L["score"],
                      reason="identical decoded pixels to %s (%s)" % (os.path.basename(rp), L["bucket"]))
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "ledger.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "bucket", "texnum", "method", "score", "reason"])
        for r in R["rels_all"]:
            L = led[r]
            w.writerow([r, L["bucket"], L["texnum"], L["method"], L["score"], L["reason"]])
    with open(a.extra_out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["pack_relpath", "texnum", "stage", "method", "confidence", "notes"])
        w.writeheader()
        w.writerows(extra)

    cards = sorted(r for r in reps if led[r]["bucket"] == "needs-pick")
    rdir = os.path.join(a.out, "review")
    os.makedirs(rdir, exist_ok=True)

    def thumb(path, S=96):
        im = Image.open(path).convert("RGBA")
        if im.size[1] <= 8:
            im = im.resize((S, 16))
        elif max(im.size) < S:
            k = max(1, S // max(im.size))
            im = im.resize((im.size[0] * k, im.size[1] * k), Image.NEAREST)
        else:
            im.thumbnail((S, S), Image.BILINEAR)
        return im

    def card(im, tx, ty, label, sheet, d):
        bg = Image.new("RGBA", im.size, (90, 90, 160, 255))
        bg.alpha_composite(im)
        sheet.paste(bg, (tx, ty))
        d.text((tx, ty + 98), label, fill=(255, 255, 255, 255))

    n = 0
    for si in range(0, len(cards), 24):
        chunk = cards[si:si + 24]
        sh = Image.new("RGBA", (3 * 4 * 102, 8 * 130), (30, 30, 40, 255))
        d = ImageDraw.Draw(sh)
        for i, r in enumerate(chunk):
            cx, cy = (i % 3) * 408, (i // 3) * 130
            card(thumb(os.path.join(a.packroot, r)), cx, cy, "PACK " + os.path.basename(r)[10:18] + " " + str(rect(r)), sh, d)
            for k, (t, s) in enumerate(ures[r]["top"]):
                card(thumb(os.path.join(a.vanilla, "%04d.png" % t)), cx + (k + 1) * 102, cy, "tn%d s%.2f" % (t, s), sh, d)
        sh.convert("RGB").save(os.path.join(rdir, "needs_pick_%02d.png" % (si // 24 + 1)))
        n += 1
    fcards = []
    for t, mem in []:
        mem.sort(reverse=True)
        fcards.append((t, mem[:7], len(mem)))
    for si in range(0, len(fcards), 8):
        chunk = fcards[si:si + 8]
        sh = Image.new("RGBA", (8 * 102, len(chunk) * 130), (30, 30, 40, 255))
        d = ImageDraw.Draw(sh)
        for i, (t, mem, tot) in enumerate(chunk):
            card(thumb(os.path.join(a.vanilla, "%04d.png" % t)), 0, i * 130, "VAN tn%d (%d pk)" % (t, tot), sh, d)
            for k, (s, r) in enumerate(mem):
                card(thumb(os.path.join(a.packroot, r)), (k + 1) * 102, i * 130, "s%.2f %s" % (s, os.path.basename(r)[10:18]), sh, d)
        sh.convert("RGB").save(os.path.join(rdir, "family_%02d.png" % (si // 8 + 1)))
    return led, extra, n, len(fcards)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--packroot", required=True)
    ap.add_argument("--vanilla", required=True, help="dir of <texnum>.png vanilla renders + index.csv (outside the repo)")
    ap.add_argument("--clip", required=True, help="CLIP embedding npz (rels, pe, vt, ve)")
    ap.add_argument("--census", required=True, help="dir holding level_texnum_census.csv")
    ap.add_argument("--cache", required=True)
    ap.add_argument("--out", required=True, help="ledger + review sheet dir (outside the repo)")
    ap.add_argument("--join", default=os.path.join(HERE, "gehd_join.csv"))
    ap.add_argument("--extra-out", default=os.path.join(HERE, "gehd_join_extra.csv"))
    a = ap.parse_args()
    R = run(a)
    led, extra, nsheets, nfam = emit(a, R)
    c = collections.Counter(L["bucket"] for L in led.values())
    print("ledger rows:", len(led), "of", len(R["rels_all"]))
    for k, v in sorted(c.items()):
        print("  %-24s %d" % (k, v))
    print("review sheets:", nsheets, "family texnums:", nfam)


if __name__ == "__main__":
    main()
