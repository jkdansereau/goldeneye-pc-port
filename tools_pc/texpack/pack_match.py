#!/usr/bin/env python3
"""pack_match.py — per-level fuzzy matcher for HD texture packs, calibrated on
maintainer feedback (D630, ROADMAP #100).

The community pack names its PNGs by a hash of its own re-encoded art, so the
non-exact-CRC part of the join has no key (D540/D620/D628): it is a picture
match. This tool scores every unjoined pack image of a level folder against
every ROM texture that has no pack file yet, puts the confident matches on a
local questionnaire *pre-selected* (skim, untick the wrong ones), offers the
top 5 for the rest, and turns the answer code back into join rows. Every
answered code is also appended to a labels file, and `calibrate` refits the
scorer on all labels - the loop gets better as it is used.

Scoring (fitted on the 256 exact-CRC joins, checked on held-out maintainer
picks): the HD art is a repaint, often cropped at a different phase of the
tile and sometimes plain grunge, so pixel-aligned NCC fails (42 % rank-1).
Features, at the ROM texture's size:
  cg / ce  max over circular shifts of grey / gradient-magnitude NCC (FFT)
  g0 / e0  the same, unshifted
  dm / ds  distance of alpha-weighted mean colour / colour spread
score = w . features. Candidates: same aspect ratio, ROM size <= pack size,
texnum not already in the pack, and - when the folder maps to a level
(ambiguity_report.FOLDER_LEVEL) - in that level's bg census or the model pool.

Subcommands (paths are arguments; nothing defaults to a machine path):
  run       --packroot P --pack-dir D --answers A [--join J] --census-dir C
            (--level NAME | --all) --out DIR
            -> DIR/picks.html, DIR/picks_manifest.json
  apply     --code FILE --out DIR --packroot P --pack-dir D --answers A
            [--labels L] [--maxdim N]
  calibrate --labels L [--join J] --packroot P --census-dir C --model M
            -> refits weights + accept thresholds into M (JSON)

Vanilla renders come from content_scorer.ensure_render (scratch/tex_render,
rendered on demand; needs data/ge007.<region>.z64 + imagelist).
"""
import argparse, base64, csv, hashlib, io, json, os, sys
from collections import defaultdict

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))
from pack_cap import cap_file, DEFAULT_MAXDIM          # noqa: E402
from ambiguity_report import FOLDER_LEVEL             # noqa: E402

DEFAULT_MODEL = {
    # fitted 2026-10-10 on 255 exact-CRC joins; held-out maintainer picks 67 %
    # rank-1 over all ROM textures, 79 % under level scoping + pack exclusion
    "w": [1.0, 0.5, 0.5, 0.5, -2.0, -2.0],
    "accept_score": 0.3, "accept_margin": 0.2, "variant_ncc": 0.9, "topk": 5,
}

# --- features ----------------------------------------------------------------

def _grad(a):
    gx = np.roll(a, -1, -1) - np.roll(a, 1, -1)
    gy = np.roll(a, -1, -2) - np.roll(a, 1, -2)
    return np.hypot(gx, gy)

def _zn(a):
    a = a - a.mean(axis=(-2, -1), keepdims=True)
    return a / (np.sqrt((a * a).sum(axis=(-2, -1), keepdims=True)) + 1e-6)

def _colstats(rgba):
    rgb = rgba[..., :3].reshape(-1, 3).astype(float)
    w = rgba[..., 3].reshape(-1).astype(float) / 255.0
    if w.sum() < 1:
        w = np.ones_like(w)
    m = (rgb * w[:, None]).sum(0) / w.sum()
    sd = np.sqrt(((rgb - m) ** 2 * w[:, None]).sum(0) / w.sum())
    return np.concatenate([m, sd])


class Targets:
    """Every renderable ROM texture, grouped by size, with FFTs precomputed."""

    def __init__(self, render_dir, texnums=None):
        grp = defaultdict(lambda: ([], [], [], []))
        for f in sorted(os.listdir(render_dir)):
            stem = f[:-4]
            if not (f.endswith(".png") and stem.isdigit()):
                continue
            t = int(stem)
            if texnums is not None and t not in texnums:
                continue
            im = Image.open(os.path.join(render_dir, f)).convert("RGBA")
            if min(im.size) < 4:
                continue
            a = np.asarray(im.convert("L"), float)
            if a.std() < 1:
                continue
            g = grp[im.size]
            g[0].append(t); g[1].append(a); g[2].append(_grad(a)); g[3].append(_colstats(np.asarray(im)))
        self.by_size = {}
        self.grey = {}
        for sz, (tns, G, E, C) in grp.items():
            G = _zn(np.array(G)); E = _zn(np.array(E))
            self.by_size[sz] = (np.array(tns), np.fft.rfft2(G), np.fft.rfft2(E), G, E, np.array(C))
            for t, g in zip(tns, G):
                self.grey[t] = g

    def features(self, path):
        """[(texnum, np.array(6 features))] for every size-compatible target."""
        im = Image.open(path).convert("RGBA")
        w, h = im.size
        out = []
        for sz, (tns, FG, FE, G, E, C) in self.by_size.items():
            if abs(w / h - sz[0] / sz[1]) > 0.01 or sz[0] > w:
                continue
            small = im.resize(sz, Image.LANCZOS)
            a = np.asarray(small.convert("L"), float)
            ga = _zn(a); ea = _zn(_grad(a))
            cg = np.fft.irfft2(FG * np.conj(np.fft.rfft2(ga)), s=ga.shape).reshape(len(tns), -1).max(1)
            ce = np.fft.irfft2(FE * np.conj(np.fft.rfft2(ea)), s=ea.shape).reshape(len(tns), -1).max(1)
            g0 = (G * ga).sum(axis=(-2, -1)); e0 = (E * ea).sum(axis=(-2, -1))
            cs = _colstats(np.asarray(small))
            dm = np.linalg.norm(C[:, :3] - cs[:3], axis=1) / 255.0
            ds = np.linalg.norm(C[:, 3:] - cs[3:], axis=1) / 255.0
            F = np.stack([cg, ce, g0, e0, dm, ds], 1)
            out += [(int(t), F[i]) for i, t in enumerate(tns)]
        return out

    def variant(self, a, b, thr):
        """Two ROM textures that are the same art (palette/lettering variants)."""
        x, y = self.grey.get(a), self.grey.get(b)
        return x is not None and y is not None and x.shape == y.shape and float((x * y).sum()) > thr


def rank(targets, feats, w, allowed, variant_thr):
    """Sorted [(score, texnum)] over allowed, plus (margin to the best
    non-variant competitor, whether the top has a variant in the top 4)."""
    cand = sorted(((float(np.dot(w, f)), t) for t, f in feats if t in allowed), reverse=True)
    if not cand:
        return cand, 0.0, False
    top = cand[0][1]
    nv = [c for c in cand[1:] if not targets.variant(c[1], top, variant_thr)]
    margin = cand[0][0] - (nv[0][0] if nv else cand[0][0] - 1.0)
    hasvar = any(targets.variant(c[1], top, variant_thr) for c in cand[1:4])
    return cand, margin, hasvar


# --- shared inputs -----------------------------------------------------------

def render_dir_for_repo():
    import content_scorer as CS
    return CS.RENDER_DIR

def ensure_renders(texnums=None):
    import content_scorer as CS
    rom, rows = CS.texheader.load("ntsc-final")
    for t in (range(len(rows)) if texnums is None else texnums):
        try:
            CS.ensure_render(rom, rows, t)
        except Exception:
            pass

def load_pools(census_dir):
    lvl = defaultdict(set)
    for r in csv.DictReader(open(os.path.join(census_dir, "level_texnum_census.csv"))):
        lvl[r["level_flag"]].add(int(r["texnum"]))
    models = {int(r["texnum"]) for r in csv.DictReader(open(os.path.join(census_dir, "model_texnum_census.csv")))}
    return lvl, models

def folder_pool(rel, lvl, models):
    folder = "/".join(rel.split("/")[:2])
    flags = FOLDER_LEVEL.get(folder)
    if not flags:
        return None   # global folder: no scoping
    pool = set(models)
    for fl in flags:
        pool |= lvl.get(fl, set())
    return pool

def pack_texnums(pack_dir):
    out = set()
    for dp, _d, fs in os.walk(pack_dir):
        for f in fs:
            if f.lower().endswith(".png") and f[:-4].isdigit():
                out.add(int(f[:-4]))
    return out

def used_rels(answers, join):
    used = set()
    if answers and os.path.exists(answers):
        for r in csv.DictReader(open(answers, newline="")):
            if r["choice"] not in ("none", ""):
                used.add(r["pack_relpath"])
    if join and os.path.exists(join):
        for r in csv.DictReader(open(join, newline="")):
            used.add(r["pack_relpath"])
    return used

def load_model(path):
    m = dict(DEFAULT_MODEL)
    if path and os.path.exists(path):
        m.update(json.load(open(path)))
    return m


# --- questionnaire -----------------------------------------------------------

def _thumb(path, pixel=False, S=150):
    im = Image.open(path).convert("RGBA")
    bg = Image.new("RGBA", im.size, (255, 0, 255, 255)); bg.alpha_composite(im)
    im = bg.convert("RGB"); s = S / max(im.size)
    im = im.resize((max(1, int(im.width * s)), max(1, int(im.height * s))),
                   Image.NEAREST if pixel else Image.LANCZOS)
    b = io.BytesIO()
    if pixel:
        im.save(b, "PNG", optimize=True); kind = "png"
    else:
        im.save(b, "JPEG", quality=80); kind = "jpeg"
    return "data:image/%s;base64,%s" % (kind, base64.b64encode(b.getvalue()).decode())

PAGE = r'''<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Texture Picks</title><style>
:root{--bg:#16181b;--fg:#e8e8e8;--mut:#9aa0a6;--card:#202328;--acc:#4ea1ff;--sel:#1f3b5a;--auto:#2f5a2f}
body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.4 system-ui,sans-serif}
header{position:sticky;top:0;background:#0f1113;padding:10px 16px;border-bottom:1px solid #333;display:flex;gap:12px;align-items:center;flex-wrap:wrap;z-index:2}
header b{font-size:16px} #prog{color:var(--mut)} button{background:var(--acc);color:#000;border:0;border-radius:6px;padding:7px 12px;font-weight:600;cursor:pointer}
#code{flex:1;min-width:200px;font:12px monospace;background:#000;color:#9f9;border:1px solid #333;padding:6px;border-radius:4px}
main{padding:12px 16px;max-width:1200px;margin:auto} h2{margin:24px 0 4px;font-size:15px} .sub{color:var(--mut);margin:0 0 8px}
.card{background:var(--card);border-radius:8px;padding:10px;margin:8px 0;display:flex;gap:14px;flex-wrap:wrap}
.ttl{width:100%;font-weight:600} .ref,.opt{display:flex;flex-direction:column;align-items:center;gap:4px;font-size:12px}
.ref{padding-right:14px;border-right:1px solid #444} .opt{cursor:pointer;border:2px solid transparent;border-radius:6px;padding:4px;min-width:110px;justify-content:center}
.opt:hover{border-color:#555} .opt.on{border-color:var(--acc);background:var(--sel)} .opt.on.pre{background:var(--auto)}
img{max-width:150px;max-height:150px} .opts{display:flex;gap:8px;flex-wrap:wrap} .txt{padding:20px 10px;color:var(--mut)}
</style></head><body><header><b>Texture picks</b><span id="prog"></span>
<input id="code" readonly><button id="copy">Copy code</button></header><main id="m"></main>
<script>
const ITEMS=__ITEMS__,SECS=__SECS__,KEY='__KEY__';let ans={};try{ans=JSON.parse(localStorage.getItem(KEY)||'{}')}catch(e){}
for(const it of ITEMS){if(it.pre&&!(it.id in ans))ans[it.id]=it.pre}
const m=document.getElementById('m');
function save(){try{localStorage.setItem(KEY,JSON.stringify(ans))}catch(e){}}
function render(){m.innerHTML='';let sec='';for(const it of ITEMS){if(it.sec!==sec){sec=it.sec;const h=document.createElement('h2');h.textContent=SECS[sec][0];m.appendChild(h);
const p=document.createElement('p');p.className='sub';p.textContent=SECS[sec][1];m.appendChild(p)}
const c=document.createElement('div');c.className='card';c.innerHTML='<div class="ttl">'+it.title+'</div>';
const r=document.createElement('div');r.className='ref';r.innerHTML='<img src="'+it.img+'"><span>HD pack image</span>';c.appendChild(r);
const os=document.createElement('div');os.className='opts';
for(const o of it.opts){const d=document.createElement('div');d.className='opt'+(ans[it.id]===o.v?' on':'')+(it.pre===o.v?' pre':'');
d.innerHTML=(o.img?'<img src="'+o.img+'">':'<div class="txt">&nbsp;</div>')+'<span>'+o.label+'</span>';
d.onclick=()=>{ans[it.id]=o.v;save();render()};os.appendChild(d)}
c.appendChild(os);m.appendChild(c)}upd()}
function upd(){document.getElementById('prog').textContent=Object.keys(ans).length+' / '+ITEMS.length+' answered';
document.getElementById('code').value=ITEMS.filter(i=>ans[i.id]).map(i=>i.id+'='+ans[i.id]).join(',')}
document.getElementById('copy').onclick=()=>{const e=document.getElementById('code');e.select();try{navigator.clipboard.writeText(e.value)}catch(x){document.execCommand('copy')}};
render();
</script></body></html>'''

SECTIONS = {
    "a": ["Confident matches (pre-selected)",
          "Already picked for you. Skim and click 'none' (or another texture) only where it is wrong."],
    "b": ["Possible matches",
          "Pick the original texture this HD image replaces, or 'none of these'. Score: 1.0+ is a strong match."],
}


def cmd_run(a):
    model = load_model(a.model)
    w = np.array(model["w"])
    if a.render:
        ensure_renders()
    have = pack_texnums(a.pack_dir)
    used = used_rels(a.answers, a.join)
    if a.labels and os.path.exists(a.labels):
        # already answered (incl. 'none'): do not ask again
        used |= {r["pack_relpath"] for r in csv.DictReader(open(a.labels, newline=""))}
    usedhash = {hashlib.md5(open(os.path.join(a.packroot, r), "rb").read()).hexdigest()
                for r in used if os.path.exists(os.path.join(a.packroot, r))}
    lvl, models = load_pools(a.census_dir)
    rdir = render_dir_for_repo()
    T = Targets(rdir)

    # every pack folder holding PNGs (Hacks/ is model-pack art, never a
    # vanilla texnum); --level matches a substring of the folder path, so
    # "Dam", "Effects" or "UI/Fonts" all work
    folders = []
    for dp, _d, fs in os.walk(a.packroot):
        rel = os.path.relpath(dp, a.packroot).replace(os.sep, "/")
        if rel == "." or rel.split("/")[0] == "Hacks" or not any(f.lower().endswith(".png") for f in fs):
            continue
        if a.all or (a.level and a.level.lower() in rel.lower()):
            folders.append(rel)
    folders.sort()
    if not folders:
        sys.exit("no pack folder matches --level %r" % a.level)

    items, seen, stats = [], set(), defaultdict(int)
    for folder in folders:
        for f in sorted(os.listdir(os.path.join(a.packroot, folder))):
            rel = folder + "/" + f
            if not f.lower().endswith(".png") or rel in used:
                continue
            path = os.path.join(a.packroot, rel)
            hsh = hashlib.md5(open(path, "rb").read()).hexdigest()
            if hsh in usedhash or hsh in seen:
                stats["duplicate art"] += 1
                continue
            seen.add(hsh)
            pool = folder_pool(rel, lvl, models)
            allowed = {t for t in T.grey if t not in have and (pool is None or t in pool)}
            cand, margin, hasvar = rank(T, T.features(path), w, allowed, model["variant_ncc"])
            if not cand or cand[0][0] < a.min_score:
                stats["no candidate"] += 1
                continue
            confident = cand[0][0] >= model["accept_score"] and margin >= model["accept_margin"] and not hasvar
            sec = "a" if confident else "b"
            stats["confident" if confident else "review"] += 1
            top = cand[:1] if confident else cand[:model["topk"]]
            hid = hashlib.md5(rel.encode()).hexdigest()[:8]
            opts = [{"v": str(t), "label": "texnum %d (%.2f)" % (t, s),
                     "img": _thumb(os.path.join(rdir, "%04d.png" % t), pixel=True)} for s, t in top]
            opts.append({"v": "N", "label": "none of these"})
            items.append({"id": hid, "rel": rel, "sec": sec, "pre": str(top[0][1]) if confident else "",
                          "title": "%s  (%dx%d)" % (rel.split("/", 1)[1], *Image.open(path).size),
                          "img": _thumb(path), "opts": opts,
                          "offered": [t for _s, t in top], "score": top[0][0], "margin": margin})
    items.sort(key=lambda it: (it["sec"], -it["score"]))
    os.makedirs(a.out, exist_ok=True)
    key = "texpicks-" + hashlib.md5(a.out.encode()).hexdigest()[:8]
    page = (PAGE.replace("__ITEMS__", json.dumps([{k: v for k, v in it.items() if k not in ("offered", "score", "margin", "rel")}
                                                 for it in items]))
                .replace("__SECS__", json.dumps(SECTIONS)).replace("__KEY__", key))
    open(os.path.join(a.out, "picks.html"), "w", encoding="utf-8").write(page)
    json.dump([{k: it[k] for k in ("id", "rel", "offered", "score", "margin", "pre")} for it in items],
              open(os.path.join(a.out, "picks_manifest.json"), "w"), indent=1)
    print("folders: %d (%s%s)" % (len(folders), ", ".join(folders[:6]), ", ..." if len(folders) > 6 else ""))
    print("cards: %d (%s)" % (len(items), ", ".join("%s %d" % kv for kv in sorted(stats.items()))))
    print("wrote %s" % os.path.join(a.out, "picks.html"))


def cmd_apply(a):
    man = {it["id"]: it for it in json.load(open(os.path.join(a.out, "picks_manifest.json")))}
    code = open(a.code).read().strip()
    picks = defaultdict(list)          # texnum -> [rel]
    labels = []
    for kv in filter(None, code.split(",")):
        k, v = kv.split("=")
        it = man.get(k)
        if not it:
            print("unknown card %s (wrong manifest?)" % k); continue
        labels.append((it["rel"], -1 if v == "N" else int(v), ";".join(map(str, it["offered"]))))
        if v != "N":
            picks[int(v)].append(it)
    if a.labels:
        new = not os.path.exists(a.labels)
        with open(a.labels, "a", newline="") as fh:
            wr = csv.writer(fh)
            if new:
                wr.writerow(["pack_relpath", "texnum", "offered"])
            wr.writerows(labels)
    final = {}
    for t, its in picks.items():
        best = max(its, key=lambda it: it["score"])
        final[t] = best["rel"]
        if len(its) > 1:
            print("texnum %d picked for %d images; kept the best-scoring %s" % (t, len(its), best["rel"]))
    raw = open(a.answers, newline="").read() if os.path.exists(a.answers) else ""
    nl = "\r\n" if "\r\n" in raw else "\n"
    rows = list(csv.DictReader(io.StringIO(raw))) if raw else []
    byp = {r["pack_relpath"]: r for r in rows}
    for t, rel in final.items():
        for r in rows:
            if r["choice"] == str(t) and r["pack_relpath"] != rel:
                r["choice"] = "none"
        if rel in byp:
            byp[rel]["choice"] = str(t)
        else:
            row = {"pack_relpath": rel, "choice": str(t)}; rows.append(row); byp[rel] = row
        if not a.dry_run:
            cap_file(os.path.join(a.packroot, rel), os.path.join(a.pack_dir, "%04d.png" % t), a.maxdim)
    if not a.dry_run:
        with open(a.answers, "w", newline="") as fh:
            wr = csv.DictWriter(fh, fieldnames=["pack_relpath", "choice"], lineterminator=nl)
            wr.writeheader(); wr.writerows(rows)
    print("%d answers (%d matches, %d none)%s" % (len(labels), len(final), sum(t < 0 for _r, t, _o in labels),
                                                 " [dry run]" if a.dry_run else ""))


def cmd_calibrate(a):
    import itertools
    lvl, models = load_pools(a.census_dir)
    T = Targets(render_dir_for_repo())
    rows = []
    if a.join:
        for r in csv.DictReader(open(a.join, newline="")):
            if not r["pack_relpath"].startswith("Hacks"):
                rows.append((r["pack_relpath"], int(r["texnum"]), None))
    for r in csv.DictReader(open(a.labels, newline="")):
        rows.append((r["pack_relpath"], int(r["texnum"]),
                     [int(x) for x in r["offered"].split(";") if x] if r.get("offered") else None))
    data = []
    for rel, tn, offered in rows:
        path = os.path.join(a.packroot, rel)
        if not os.path.exists(path):
            continue
        pool = folder_pool(rel, lvl, models)
        feats = [(t, f) for t, f in T.features(path) if pool is None or t in pool or t == tn]
        if feats:
            data.append((tn, offered, feats))
    pos = [d for d in data if d[0] >= 0]
    print("labels: %d positive, %d none" % (len(pos), len(data) - len(pos)))

    def r1(w):
        return np.mean([max(f, key=lambda x: np.dot(w, x[1]))[0] == tn for tn, _o, f in pos])
    best = None
    for c in itertools.product([0, .5, 1], [0, .5, 1], [0, .5], [0, .5], [0, 1, 2, 4], [0, 1, 2, 4]):
        w = np.array([c[0], c[1], c[2], c[3], -c[4], -c[5]])
        if w.any():
            s = r1(w)
            if best is None or s > best[0]:
                best = (s, w)
    s, w = best
    print("weights %s: rank-1 %.0f %% (level-scoped)" % (w.tolist(), 100 * s))
    # thresholds: the loosest (score, margin) with no wrong accept on the labels
    trials = []
    for tn, offered, f in data:
        cand, margin, hasvar = rank(T, f, w, {t for t, _ in f}, DEFAULT_MODEL["variant_ncc"])
        top = cand[0][1]
        if tn >= 0:
            wrong = top != tn
        else:
            wrong = offered is not None and top in offered   # 'none' only rules out what was shown
            if offered is not None and top not in offered:
                continue
        trials.append((cand[0][0], margin, hasvar, wrong))
    choice = None
    for sc in np.arange(0.2, 2.01, 0.05):
        for mg in np.arange(0.05, 1.01, 0.05):
            acc = [t for t in trials if t[0] >= sc and t[1] >= mg and not t[2]]
            bad = sum(t[3] for t in acc)
            if bad <= a.max_wrong_rate * max(len(acc), 1) and (choice is None or len(acc) > choice[2]):
                choice = (float(sc), float(mg), len(acc), bad)
    model = load_model(a.model)
    model["w"] = w.tolist()
    if choice:
        model["accept_score"], model["accept_margin"] = round(choice[0], 2), round(choice[1], 2)
        print("accept: score >= %.2f, margin >= %.2f -> %d of %d labels pre-selected, %d wrong"
              % (choice[0], choice[1], choice[2], len(trials), choice[3]))
    json.dump(model, open(a.model, "w"), indent=1)
    print("wrote %s" % a.model)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--packroot", required=True); r.add_argument("--pack-dir", required=True)
    r.add_argument("--answers"); r.add_argument("--join")
    r.add_argument("--census-dir", required=True); r.add_argument("--out", required=True)
    r.add_argument("--model"); r.add_argument("--min-score", type=float, default=0.2)
    r.add_argument("--labels", help="skip images already answered in this labels file")
    r.add_argument("--render", action="store_true", help="render any missing vanilla textures first")
    g = r.add_mutually_exclusive_group(required=True)
    g.add_argument("--level"); g.add_argument("--all", action="store_true")
    p = sub.add_parser("apply")
    p.add_argument("--code", required=True); p.add_argument("--out", required=True)
    p.add_argument("--packroot", required=True); p.add_argument("--pack-dir", required=True)
    p.add_argument("--answers", required=True); p.add_argument("--labels")
    p.add_argument("--maxdim", type=int, default=DEFAULT_MAXDIM); p.add_argument("--dry-run", action="store_true")
    c = sub.add_parser("calibrate")
    c.add_argument("--labels", required=True); c.add_argument("--join")
    c.add_argument("--packroot", required=True); c.add_argument("--census-dir", required=True)
    c.add_argument("--model", required=True)
    c.add_argument("--max-wrong-rate", type=float, default=0.03,
                   help="largest tolerated wrong fraction among pre-selected matches")
    a = ap.parse_args()
    {"run": cmd_run, "apply": cmd_apply, "calibrate": cmd_calibrate}[a.cmd](a)


if __name__ == "__main__":
    main()
