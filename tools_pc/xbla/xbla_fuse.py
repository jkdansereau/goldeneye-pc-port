#!/usr/bin/env python3
"""All-level spatial voting + fusion of every signal into xbla_map.csv.

  xbla_fuse.py vote --repo <port checkout with data/*.z64> --dump <Bean/files> --cache <extract cache>
                    --levels xbla_levels.csv --out <votes dir> [--only <xbla dir> ...]
      per verified level: N64 room triangles * level scale, vote for `original` and `new` (IoU method)
      -> <votes dir>/votes_<dir>_<set>.csv  (ord, hash, winner, iou, recall, tris, top = tn:iou:recall:prec ...)
  xbla_fuse.py fuse --votes <votes dir> --raw <xbla_match.py --raw output> --cache <extract cache>
                    --vanilla <N64 pngs + index.csv> --levels xbla_levels.csv --out xbla_map.csv
      signals: spatial (votes), bridge (phase-1 method b), pixel (best-of-8 NCC at N64 res, or phase-1 a/c rows).
      See docs/dev/XBLA-TEXTURES.md "All-level fusion". All paths are arguments.
"""
import argparse, csv, os, sys
from collections import defaultdict
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

TH = dict(conf_iou=0.8, conf_rec=0.5, strong_iou=0.9, strong_rec=0.7, cand_iou=0.5, cand_rec=0.3,
          px_ok=0.85, px_cand=0.6, px_min=0.5, atlas_rec=0.25, atlas_prec=0.5)
ORDER = {'confirmed': 3, 'candidate': 2, 'atlas': 1}


# ------------------------------------------------------------------ vote
def cmd_vote(a):
    import xbla_spatial as S
    levels = [r for r in csv.DictReader(open(a.levels)) if r['status'] == 'verified']
    hashes = {}
    for r in csv.DictReader(open(os.path.join(a.cache, 'index.csv'))):
        hashes[(r['set'], r['rel'], int(r['ord']))] = r['hash']
    os.makedirs(a.out, exist_ok=True)
    for lv in levels:
        d = lv['xbla_dir']
        if a.only and d not in a.only:
            continue
        T64, X64, _ = S.n64_triangles(a.repo, lv['n64_bg'][3:-6])
        k = X64 >= 0
        T64, X64 = T64[k] * float(lv['scale']), X64[k]
        g = S.Grid(T64, cell=256.0 * max(1.0, float(lv["scale"]) / 2))
        for st in ('original', 'new'):
            p = os.path.join(a.dump, st, 'background', d, 'default.bin')
            if not os.path.exists(p):
                continue
            T, X, ntex = S.xbla_triangles(p)
            res = S.vote_all(g, X64, T, X, 3.0)
            with open(os.path.join(a.out, 'votes_%s_%s.csv' % (d, st)), 'w', newline='') as f:
                w = csv.writer(f)
                w.writerow('ord hash winner iou recall tris top'.split())
                for o, v in sorted(res.items()):
                    if o < 0:
                        continue
                    s = sorted(v['votes'].items(), key=lambda kv: -kv[1])
                    top = ' '.join('%d:%.3f:%.3f:%.3f' % (t, x / 1e6, v['rec'][t], v['prec'][t])
                                   for t, x in s[:6] if x / 1e6 >= 0.02)
                    w.writerow([o, hashes.get((st, 'background/' + d, o), ''), s[0][0] if s else '',
                                '%.3f' % (s[0][1] / 1e6) if s else '',
                                '%.3f' % v['rec'][s[0][0]] if s else '', v['tris'], top])
            print(d, st, 'ordinals', len(res), flush=True)


# ------------------------------------------------------------------ fuse
def asset_id(st, rel, o, h):
    return '%s/%s#%d:%s' % (st, rel, o, h)


def rank(x):
    return (ORDER[x['status']], 0 if x['signals'] == 'weak' else x['signals'].count('+') + 1,
            x['iou'] if x['iou'] != '' else 0, x['score'])


def cmd_fuse(a):
    import xbla_match as M
    n64 = M.N64(a.vanilla)
    tex2g = {int(t): int(n64.group[i]) for i, t in enumerate(n64.tex)}
    gmem = {int(g): [int(n64.tex[i]) for i in m] for g, m in n64.members.items()}
    idx = {}
    for r in csv.DictReader(open(os.path.join(a.cache, 'index.csv'))):
        if r['status'] == 'ok':
            idx[(r['set'], r['rel'], int(r['ord']))] = r
    raw = defaultdict(list)
    for r in csv.DictReader(open(a.raw)):
        raw[r['asset']].append(dict(tn=int(r['texnum']), orient=int(r['orient']), method=r['method'],
                                    score=float(r['score']), margin=float(r['margin']), status=r['status']))
    levels = list(csv.DictReader(open(a.levels)))
    pxc = {}

    def px(st, rel, o, tn):
        """best-of-8 colour NCC of the XBLA picture vs N64 texnum at the N64 picture's resolution -> (score, orient)."""
        key = (st, rel, o, tn)
        if key in pxc:
            return pxc[key]
        r = idx[(st, rel, o)]
        xb = M._rgb_black(Image.open(M.cache_png(a.cache, r)))
        if tn not in M._N64FULL:
            M._N64FULL[tn] = np.asarray(M._rgb_black(Image.open(os.path.join(n64.path, '%04d.png' % tn))), np.float32)
        nf = M._N64FULL[tn]
        h, w = nf.shape[:2]
        best = (-1.0, 1)
        for ori in range(8):
            asp = (xb.height / xb.width) if ori & 4 else (xb.width / xb.height)
            if not 0.7 < asp / (w / h) < 1.43:
                continue
            xf = np.asarray(M._orient_img(xb, ori).resize((w, h), Image.BOX), np.float32)
            u, v = xf.ravel() - xf.mean(), nf.ravel() - nf.mean()
            dd = np.linalg.norm(u) * np.linalg.norm(v)
            sc = float(u @ v / dd) if dd > 1e-3 else -1
            if sc > best[0]:
                best = (sc, ori)
        pxc[key] = best
        return best

    rows = []
    for lv in levels:
        if lv['status'] != 'verified':
            continue
        d = lv['xbla_dir']
        rel = 'background/' + d
        cal_ok = cal_tot = 0
        for st in ('original', 'new'):
            vp = os.path.join(a.votes, 'votes_%s_%s.csv' % (d, st))
            if not os.path.exists(vp):
                continue
            for vr in csv.DictReader(open(vp)):
                o = int(vr['ord'])
                if (st, rel, o) not in idx:
                    continue
                aid = asset_id(st, rel, o, idx[(st, rel, o)]['hash'])
                sp, seen = [], set()
                for tok in vr['top'].split():
                    tn, iou, rec, prec = tok.split(':')
                    tn = int(tn)
                    g = tex2g.get(tn)
                    if g is None or g in seen:
                        continue
                    seen.add(g)
                    sp.append((g, float(iou), float(rec), float(prec), tn))
                rr = raw.get(aid, [])
                Gs = None
                if sp and sp[0][1] >= TH['conf_iou'] and sp[0][2] >= TH['conf_rec']:
                    Gs = sp[0][0]
                if st == 'original':
                    ph = [x for x in rr if x['method'] == 'a' and x['status'] == 'confirmed']
                    if Gs is not None and ph:
                        cal_tot += 1
                        cal_ok += any(tex2g[x['tn']] == Gs for x in ph)
                at = [x for x in sp if x[2] >= TH['atlas_rec'] and x[3] >= TH['atlas_prec']]
                is_atlas = st == 'new' and len(at) >= 2
                atg = {x[0] for x in at}
                groups = {}

                def ent(g):
                    return groups.setdefault(g, dict(spatial=None, b=None, a=None, c=None, px=None))
                for (g, iou, rec, prec, tn) in sp:
                    if iou >= 0.3 or rec >= 0.25:
                        ent(g)['spatial'] = (iou, rec, prec, tn)
                for x in rr:
                    ent(tex2g[x['tn']])[x['method']] = x
                for g, e in groups.items():
                    e['tn'] = e['spatial'][3] if e['spatial'] else (e['b'] or e['a'] or e['c'])['tn']
                    e['px'] = px(st, rel, o, e['tn'])
                for g, e in groups.items():
                    s_ = e['spatial']
                    spc = bool(s_) and g == Gs
                    sps = spc and s_[0] >= TH['strong_iou'] and s_[1] >= TH['strong_rec']
                    spk = bool(s_) and s_[0] >= TH['cand_iou'] and s_[1] >= TH['cand_rec']
                    pxo = e['px'][0] >= TH['px_ok']
                    pxk = e['px'][0] >= TH['px_cand']
                    b, ca, cc = e['b'], e['a'], e['c']
                    sig = []
                    if spk:
                        sig.append('spatial')
                    if b:
                        sig.append('bridge')
                    if pxo or (ca and ca['score'] >= TH['px_ok']) or (cc and cc['score'] >= TH['px_ok']):
                        sig.append('pixel')
                    if not sig and (b or ca or cc or pxk):
                        sig.append('weak')
                    if not sig:
                        continue
                    status = 'candidate'
                    if st == 'original':
                        if ca and ca['status'] == 'confirmed':
                            status = 'confirmed'
                        elif spc and (pxo or sps or (ca and ca['score'] >= TH['px_ok'])):
                            status = 'confirmed'
                    else:
                        other_conf = Gs is not None and g != Gs
                        if spc and e['px'][0] >= TH['px_min'] and (b or pxo or sps):
                            status = 'confirmed'
                        elif not other_conf and ((b and b['status'] == 'confirmed') or (cc and cc['status'] == 'confirmed')):
                            status = 'confirmed'
                    if is_atlas and (status == 'confirmed' or g in atg):
                        status = 'atlas'
                    src = b or ca or cc
                    method = 's' if s_ and (spc or not src) else (src['method'] if src else 's')
                    px_s, px_o = e['px']
                    orient = px_o if px_s >= TH['px_cand'] else (src['orient'] if src else 1)
                    score = px_s if px_s > -1 else (src['score'] if src else s_[0])
                    margin = s_[1] if (status == 'atlas' and s_) else (s_[0] if s_ else src['margin'])
                    rows.append(dict(g=g, st=st, asset=aid, orient=orient, method=method, score=round(score, 3),
                                     margin=round(margin, 3), status=status, signals='+'.join(sig),
                                     iou=round(s_[0], 3) if s_ else ''))
        lv['cal_agree'], lv['cal_total'] = cal_ok, cal_tot
        print(d, 'calibration', cal_ok, cal_tot, flush=True)

    # assets of levels that were not voted keep their phase-1 rows
    done = {x['asset'] for x in rows}
    for aid, rr in raw.items():
        if aid in done:
            continue
        for x in rr:
            sig = {'a': 'pixel', 'b': 'bridge+pixel' if x['status'] == 'confirmed' else 'bridge', 'c': 'pixel'}[x['method']]
            rows.append(dict(g=tex2g[x['tn']], st=aid.split('/')[0], asset=aid, orient=x['orient'], method=x['method'],
                             score=x['score'], margin=x['margin'], status=x['status'], signals=sig, iou=''))
    # group expansion, then one row per (texnum, set): confirmed > candidate > atlas, then #signals, iou, score
    best = {}
    for x in rows:
        for tn in gmem[x['g']]:
            k = (tn, x['st'])
            if k not in best or rank(x) > rank(best[k]):
                best[k] = dict(x, texnum=tn)
    final = sorted(best.values(), key=lambda x: (x['texnum'], x['asset']))
    with open(a.out, 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow('texnum asset orient method score margin status signals iou'.split())
        for x in final:
            w.writerow([x['texnum'], x['asset'], x['orient'], x['method'], x['score'], x['margin'], x['status'],
                        x['signals'], x['iou']])
    print('wrote', a.out, len(final))
    cols = list(levels[0].keys())
    for c in ('cal_agree', 'cal_total'):
        if c not in cols:
            cols.append(c)
    with open(a.levels_out or a.levels, 'w', newline='') as f:
        w = csv.DictWriter(f, cols)
        w.writeheader()
        w.writerows(levels)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    v = sub.add_parser('vote')
    v.add_argument('--repo', required=True)
    v.add_argument('--dump', required=True)
    v.add_argument('--cache', required=True)
    v.add_argument('--levels', required=True)
    v.add_argument('--out', required=True)
    v.add_argument('--only', nargs='*')
    f = sub.add_parser('fuse')
    f.add_argument('--votes', required=True)
    f.add_argument('--raw', required=True)
    f.add_argument('--cache', required=True)
    f.add_argument('--vanilla', required=True)
    f.add_argument('--levels', required=True)
    f.add_argument('--levels-out')
    f.add_argument('--out', required=True)
    a = ap.parse_args()
    (cmd_vote if a.cmd == 'vote' else cmd_fuse)(a)


if __name__ == '__main__':
    main()
