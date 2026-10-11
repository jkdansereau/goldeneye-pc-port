#!/usr/bin/env python3
"""Map XBLA ('Bean') textures to N64 texture numbers. Output: xbla_map.csv (no image data).

usage: xbla_match.py --cache <cache dir from xbla_extract.py> --vanilla <dir of <texnum>.png + index.csv>
                     --dump <Bean/files> --out xbla_map.csv [--review <dir>] [--theta-b X] [--theta-c X]

Methods (see docs/dev/XBLA-TEXTURES.md):
  a  original\\ texture -> N64 texnum, by picture (8 orientations, composite score, margin)
  b  new\\ texture inherits the texnum of the original\\ texture it is paired with in the same
     asset path, pairing by rendergraph material first-use order (aligned by DP when counts
     differ); confirmed only when the pixels agree
  c  new\\ texture -> texnum by picture, per-asset-path one-to-one assignment restricted to the
     texnums that path's original\\ file matched, global fallback as candidate
orient: transform applied to the XBLA image to get the N64 image: bit2 transpose first, then
bit0 flip vertical, bit1 flip horizontal (XBLA is mostly orient 1 = vertically flipped).
"""
import argparse, csv, hashlib, os, random, sys
from collections import defaultdict
import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from caff import Caff, materials

G = 32  # feature grid


def variants(a):
    """a (G,G,3) -> list of 8 oriented copies (index = orient code)."""
    out = []
    for o in range(8):
        v = a.transpose(1, 0, 2) if o & 4 else a
        if o & 1:
            v = v[::-1]
        if o & 2:
            v = v[:, ::-1]
        out.append(np.ascontiguousarray(v))
    return np.stack(out)


def _norm(x):
    x = x.reshape(x.shape[0], -1).astype(np.float32)
    x = x - x.mean(1, keepdims=True)
    n = np.linalg.norm(x, axis=1, keepdims=True)
    return x / np.maximum(n, 1e-6), n[:, 0]


def descr(arr):
    """arr (K,G,G,3) float -> color-ncc vec, edge-ncc vec, 64-bin histogram, flat flag (K,)."""
    col, nrm = _norm(arr)
    luma = arr.mean(-1)
    gy = np.abs(np.diff(luma, axis=1))[:, :, :-1] if luma.shape[1] > 1 else luma
    gx = np.abs(np.diff(luma, axis=2))[:, :-1, :]
    edge, _ = _norm(gx + gy)
    q = (arr // 64).clip(0, 3).astype(np.int32)
    idx = q[..., 0] * 16 + q[..., 1] * 4 + q[..., 2]
    hist = np.stack([np.bincount(i.ravel(), minlength=64) for i in idx]).astype(np.float32) / (G * G)
    return col, edge, hist, nrm


def load_feat(path):
    im = Image.open(path).convert('RGBA')
    bg = Image.new('RGBA', im.size, (0, 0, 0, 255))
    rgb = Image.alpha_composite(bg, im).convert('RGB')
    return im.size, np.asarray(rgb.resize((G, G), Image.BOX), np.float32)


def score_block(vd, nd, gate):
    """vd: variants descr of ONE xbla image (8 each); nd: n64 descr; gate (8,N) bool.
    Returns composite (8,N)."""
    c = vd[0] @ nd[0].T
    e = vd[1] @ nd[1].T
    h = np.minimum(vd[2][:, None, :], nd[2][None]).sum(-1)
    s = 0.5 * c + 0.3 * e + 0.2 * h
    return np.where(gate, s, -1)


class N64:
    def __init__(self, vdir):
        self.tex, self.size, feats = [], [], []
        for r in csv.DictReader(open(os.path.join(vdir, 'index.csv'))):
            p = os.path.join(vdir, '%04d.png' % int(r['texnum']))
            if not os.path.exists(p):
                continue
            sz, f = load_feat(p)
            self.tex.append(int(r['texnum']))
            self.size.append(sz)
            feats.append(f)
        self.tex = np.array(self.tex)
        self.size = np.array(self.size)
        f = np.stack(feats)
        self.d = descr(f)
        self.flat = self.d[3] < 20  # near-flat: NCC meaningless
        # identical-picture groups (same 32x32 + size): they legitimately share an HD image
        keys = [hashlib.md5(f[i].astype(np.uint8).tobytes() + self.size[i].tobytes()).hexdigest()
                for i in range(len(f))]
        gid, self.group = {}, np.zeros(len(f), int)
        for i, k in enumerate(keys):
            self.group[i] = gid.setdefault(k, len(gid))
        self.members = defaultdict(list)
        for i, g in enumerate(self.group):
            self.members[g].append(i)
        self.path = vdir

    def gate(self, sz):
        w, h = sz
        asp = np.array([(h / w) if o & 4 else (w / h) for o in range(8)])[:, None]
        nasp = (self.size[:, 0] / self.size[:, 1])[None]
        r = asp / nasp
        return (r > 0.7) & (r < 1.43)


def match_one(n64, f, restrict=None, size=None, path=None, K=6):
    """Return list of (score, n64 index, orient) best per N64 group, sorted desc."""
    v = variants(f)
    vd = descr(v)
    if (vd[3] < 20).all():
        return None
    s = score_block(vd, n64.d, n64.gate(size))
    s[:, n64.flat] = -1
    if restrict is not None:
        m = np.zeros(len(n64.tex), bool)
        m[restrict] = True
        s[:, ~m] = -1
    bo = s.argmax(0)
    bs = s[bo, np.arange(s.shape[1])]
    order = np.argsort(-bs)
    seen, out = set(), []
    for j in order:
        g = n64.group[j]
        if g in seen or bs[j] < 0:
            continue
        seen.add(g)
        out.append((float(bs[j]), int(j), int(bo[j])))
        if len(out) >= K:
            break
    if path:
        out = refine(n64, path, out)
    return out[:3]


_N64FULL = {}


def _rgb_black(im):
    im = im.convert('RGBA')
    return Image.alpha_composite(Image.new('RGBA', im.size, (0, 0, 0, 255)), im).convert('RGB')


def _orient_img(im, o):
    if o & 4:
        im = im.transpose(Image.TRANSPOSE)
    if o & 1:
        im = im.transpose(Image.FLIP_TOP_BOTTOM)
    if o & 2:
        im = im.transpose(Image.FLIP_LEFT_RIGHT)
    return im


def refine(n64, path, short):
    """Re-score a composite shortlist at the N64 picture's own resolution (colour NCC)."""
    xb = _rgb_black(Image.open(path))
    res = []
    for sc, j, o in short:
        t = int(n64.tex[j])
        if t not in _N64FULL:
            _N64FULL[t] = np.asarray(_rgb_black(Image.open(os.path.join(n64.path, '%04d.png' % t))), np.float32)
        nf = _N64FULL[t]
        h, w = nf.shape[:2]
        # orient/resize the XBLA image onto the N64 grid; also try the other orientations
        # of the shortlist entry only (orient already chosen by the composite)
        best = (-2, o)
        for oo in {o}:
            im = _orient_img(xb, oo)
            xf = np.asarray(im.resize((w, h), Image.BOX), np.float32)
            a_, b_ = xf.ravel() - xf.mean(), nf.ravel() - nf.mean()
            d = np.linalg.norm(a_) * np.linalg.norm(b_)
            v = float(a_ @ b_ / d) if d > 1e-3 else -1
            best = max(best, (v, oo))
        res.append((best[0], j, best[1]))
    res.sort(key=lambda x: -x[0])
    return res


def asset_id(r):
    return '%s/%s#%s:%s' % (r['set'], r['rel'], r['ord'], r['hash'])


def cache_png(cache, r):
    return os.path.join(cache, r['set'], '%s__%02d_%s.png' % (r['rel'].replace('/', '_'), int(r['ord']), r['hash']))


def first_use(c):
    ntex = sum(1 for _ in __import__('x360tex').read_textures(c))
    seen, order = set(), []
    for m in materials(c):
        for t in m:
            if t < ntex and t not in seen:
                seen.add(t)
                order.append(t)
    return order, ntex


def align(O, N, sim):
    """Order-preserving alignment of index lists O,N maximising summed sim(o,n) - gap."""
    gap = 0.25
    a, b = len(O), len(N)
    D = np.zeros((a + 1, b + 1))
    P = np.zeros((a + 1, b + 1), int)
    for i in range(1, a + 1):
        D[i, 0] = D[i - 1, 0] - gap
    for j in range(1, b + 1):
        D[0, j] = D[0, j - 1] - gap
    for i in range(1, a + 1):
        for j in range(1, b + 1):
            opts = (D[i - 1, j - 1] + sim(O[i - 1], N[j - 1]), D[i - 1, j] - gap, D[i, j - 1] - gap)
            P[i, j] = int(np.argmax(opts))
            D[i, j] = opts[P[i, j]]
    i, j, pairs = a, b, []
    while i > 0 and j > 0:
        if P[i, j] == 0:
            pairs.append((O[i - 1], N[j - 1]))
            i, j = i - 1, j - 1
        elif P[i, j] == 1:
            i -= 1
        else:
            j -= 1
    return pairs[::-1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cache', required=True)
    ap.add_argument('--vanilla', required=True, help='dir with <texnum>.png and index.csv (N64 originals)')
    ap.add_argument('--dump', required=True, help='Bean/files (for rendergraph material order)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--raw', help='also write every pre-dedupe row (one per asset+method; used by xbla_fuse.py)')
    ap.add_argument('--review', help='dir for candidate/spot-check sheets (outside the repo)')
    ap.add_argument('--theta-a', type=float, default=0.95, help='confirmed score, method a')
    ap.add_argument('--margin-a', type=float, default=0.02)
    ap.add_argument('--theta-b', type=float, default=0.88, help='pixel agreement for bridged rows')
    ap.add_argument('--theta-c', type=float, default=0.95, help='confirmed score, method c')
    ap.add_argument('--margin-c', type=float, default=0.04)
    ap.add_argument('--sheet-floor', type=float, default=0.60)
    ap.add_argument('--max-sheets', type=int, default=120)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()

    n64 = N64(a.vanilla)
    print('n64 textures', len(n64.tex), 'identical-groups', len(n64.members))
    rows = [r for r in csv.DictReader(open(os.path.join(a.cache, 'index.csv'))) if r['status'] == 'ok']
    feats = {}
    for r in rows:
        feats[asset_id(r)] = load_feat(cache_png(a.cache, r))

    out = []  # dict rows
    def add(r, j, o, method, score, margin, status):
        out.append(dict(texnum=int(n64.tex[j]), asset=asset_id(r), orient=o, method=method,
                        score=round(score, 3), margin=round(margin, 3), status=status, _r=r, _j=j))

    # (a) original -> texnum
    byrel = defaultdict(dict)  # rel -> ord -> (row, best list)
    amap = {}                  # asset id -> (j, orient, score)
    S = defaultdict(set)       # rel -> n64 indices matched (>= 0.85)
    for r in rows:
        if r['set'] != 'original':
            continue
        sz, f = feats[asset_id(r)]
        m = match_one(n64, f, size=sz, path=cache_png(a.cache, r))
        if not m:
            continue
        sc, j, o = m[0]
        mg = sc - (m[1][0] if len(m) > 1 else 0)
        st = 'confirmed' if sc >= a.theta_a and mg >= a.margin_a else 'candidate'
        if sc >= 0.6:
            add(r, j, o, 'a', sc, mg, st)
        amap[asset_id(r)] = (j, o, sc, mg)
        if sc >= 0.85:
            S[r['rel']].update(n64.members[n64.group[j]])
    print('a: assets scored', len(amap), 'confirmed', sum(1 for x in out if x['status'] == 'confirmed'))

    # (b) structural bridge, (c) picture + assignment
    newrows = defaultdict(list)
    for r in rows:
        if r['set'] == 'new':
            newrows[r['rel']].append(r)
    origrows = defaultdict(dict)
    for r in rows:
        if r['set'] == 'original':
            origrows[r['rel']][int(r['ord'])] = r
    bstat = dict(pairs=0, agree=0, rels=0, rels_equal=0)
    done_new = {}
    for rel, nl in sorted(newrows.items()):
        nord = {int(r['ord']): r for r in nl}
        po = os.path.join(a.dump, 'original', rel, 'default.bin')
        pn = os.path.join(a.dump, 'new', rel, 'default.bin')
        if not (os.path.exists(po) and os.path.exists(pn)):
            continue
        O, _ = first_use(Caff(po))
        N, _ = first_use(Caff(pn))
        O = [t for t in O if t in origrows[rel]]
        N = [t for t in N if t in nord]
        if not O or not N:
            continue
        bstat['rels'] += 1
        bstat['rels_equal'] += len(O) == len(N)
        def sim(o, n):
            fo, fn = feats[asset_id(origrows[rel][o])][1], feats[asset_id(nord[n])][1]
            vo, vn = _norm(fo[None])[0][0], variants(fn)
            return float((_norm(vn)[0] @ vo).max())
        pairs = list(zip(O, N)) if len(O) == len(N) else align(O, N, sim)
        for o, n in pairs:
            ao, an = asset_id(origrows[rel][o]), asset_id(nord[n])
            if ao not in amap or amap[ao][2] < 0.85:
                continue
            j = amap[ao][0]
            sz, f = feats[an]
            m = match_one(n64, f, restrict=n64.members[n64.group[j]], size=sz, path=cache_png(a.cache, nord[n]))
            if not m:
                continue
            sc, jj, oo = m[0]
            bstat['pairs'] += 1
            ok = sc >= a.theta_b
            if ok:  # a different picture that fits clearly better => the pairing is doubtful
                gm = match_one(n64, f, size=sz, path=cache_png(a.cache, nord[n]))
                if gm and n64.group[gm[0][1]] != n64.group[jj] and gm[0][0] > sc + 0.01:
                    ok = False
                    bstat['global_disagree'] = bstat.get('global_disagree', 0) + 1
            bstat['agree'] += ok
            done_new[an] = (jj, oo, sc, ok)
            add(nord[n], jj, oo, 'b', sc, sc - 0.0, 'confirmed' if ok else 'candidate')
    print('b:', bstat)

    # (c) by picture for new assets not confirmed by (b)
    nc = 0
    for rel, nl in sorted(newrows.items()):
        todo = [r for r in nl if asset_id(r) not in done_new or not done_new[asset_id(r)][3]]
        if not todo:
            continue
        restrict = sorted(S[rel]) if S.get(rel) else None
        cands = []
        for r in todo:
            sz, f = feats[asset_id(r)]
            res = None
            if restrict:
                res = match_one(n64, f, restrict=restrict, size=sz, path=cache_png(a.cache, r))
            glob = match_one(n64, f, size=sz, path=cache_png(a.cache, r))
            if not glob:
                continue
            cands.append((r, res, glob))
        used_j, used_a = set(), set()
        pool = []
        for r, res, glob in cands:
            for tag, lst in (('r', res), ('g', glob)):
                if lst:
                    sc, j, o = lst[0]
                    mg = sc - (lst[1][0] if len(lst) > 1 else 0)
                    pool.append((sc + (0.02 if tag == 'r' else 0), tag, r, j, o, sc, mg))
        pool.sort(key=lambda x: -x[0])
        for _, tag, r, j, o, sc, mg in pool:
            ai = asset_id(r)
            g = n64.group[j]
            if ai in used_a or g in used_j:
                continue
            used_a.add(ai)
            used_j.add(g)
            ok = sc >= a.theta_c and mg >= a.margin_c and tag == 'r' or (sc >= 0.95 and mg >= 0.05)
            if sc >= 0.5:
                add(r, j, o, 'c', sc, mg, 'confirmed' if ok else 'candidate')
                nc += 1
    print('c rows', nc)

    # one row per (texnum, set, method class): keep best (confirmed first, then score)
    def rank(x):
        return (x['status'] == 'confirmed', x['score'])
    best = {}
    for x in out:
        for tn in [int(n64.tex[k]) for k in n64.members[n64.group[x['_j']]]]:
            key = (tn, x['asset'].split('/')[0])
            y = dict(x, texnum=tn)
            if key not in best or rank(y) > rank(best[key]):
                best[key] = y
    final = sorted(best.values(), key=lambda x: (x['texnum'], x['asset']))
    with open(a.out, 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow('texnum asset orient method score margin status'.split())
        for x in final:
            w.writerow([x['texnum'], x['asset'], x['orient'], x['method'], x['score'], x['margin'], x['status']])
    print('wrote', a.out, len(final), 'rows')
    if a.raw:
        with open(a.raw, 'w', newline='') as f:
            w = csv.writer(f)
            w.writerow('texnum asset orient method score margin status'.split())
            for x in sorted(out, key=lambda x: (x['asset'], x['method'], -x['score'])):
                w.writerow([x['texnum'], x['asset'], x['orient'], x['method'], x['score'], x['margin'], x['status']])

    if a.review:
        make_sheets(a, final, n64, rows)


def sheet_cell(n64, x, rows_by_asset, cache, S=96):
    j = int(np.where(n64.tex == x['texnum'])[0][0])
    n = Image.open(os.path.join(n64.path, '%04d.png' % x['texnum'])).convert('RGBA')
    r = rows_by_asset[x['asset']]
    xb = Image.open(cache_png(cache, r)).convert('RGBA')
    o = x['orient']
    if o & 4:
        xb = xb.transpose(Image.TRANSPOSE)
    if o & 1:
        xb = xb.transpose(Image.FLIP_TOP_BOTTOM)
    if o & 2:
        xb = xb.transpose(Image.FLIP_LEFT_RIGHT)
    def fit(im, res):
        s = S / max(im.size)
        return im.resize((max(1, round(im.width * s)), max(1, round(im.height * s))), res)
    cell = Image.new('RGBA', (2 * S + 6, S + 14), (0, 0, 0, 255))
    for k in range(0, 2 * S + 6, 8):
        for yy in range(14, S + 14, 8):
            if (k // 8 + yy // 8) % 2:
                ImageDraw.Draw(cell).rectangle([k, yy, k + 7, yy + 7], fill=(70, 70, 70, 255))
            else:
                ImageDraw.Draw(cell).rectangle([k, yy, k + 7, yy + 7], fill=(110, 110, 110, 255))
    a, b = fit(n, Image.NEAREST), fit(xb, Image.BICUBIC)
    cell.paste(a, (0, 14), a)
    cell.paste(b, (S + 6, 14), b)
    ImageDraw.Draw(cell).text((2, 1), '%s tex%d %s %.2f' % (x['rid'], x['texnum'], x['method'], x['score']),
                              fill=(255, 255, 0, 255))
    return cell


def make_sheets(a, final, n64, rows):
    os.makedirs(a.review, exist_ok=True)
    rba = {asset_id(r): r for r in rows}
    for i, x in enumerate(final):
        x['rid'] = 'r%d' % i
    def sheets(lst, prefix, limit):
        S = 96
        for si in range(min(limit, (len(lst) + 23) // 24)):
            sh = Image.new('RGB', (4 * (2 * S + 10), 6 * (S + 18)), (30, 30, 30))
            for k, x in enumerate(lst[si * 24:si * 24 + 24]):
                try:
                    c = sheet_cell(n64, x, rba, a.cache)
                except Exception:
                    continue
                sh.paste(c.convert('RGB'), ((k % 4) * (2 * S + 10), (k // 4) * (S + 18)))
            sh.save(os.path.join(a.review, '%s_%02d.png' % (prefix, si + 1)))
        return min(limit, (len(lst) + 23) // 24)
    cand = [x for x in final if x['status'] == 'candidate' and x['score'] >= a.sheet_floor and x['asset'].startswith('new/')]
    cand.sort(key=lambda x: -x['score'])
    n = sheets(cand, 'sheet', a.max_sheets)
    print('candidate rows with sheets:', len(cand), 'sheets', n)
    rnd = random.Random(a.seed)
    conf = [x for x in final if x['status'] == 'confirmed' and x['asset'].startswith('new/')]
    rnd.shuffle(conf)
    sheets(conf, 'spot', 3)


if __name__ == '__main__':
    main()
