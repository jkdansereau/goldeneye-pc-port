#!/usr/bin/env python3
"""Level map (+ per-level uniform scale): N64 bg file (bg_<x>_all_p) -> XBLA background dir, verified by the overlap test.
For each XBLA `original/` folder, sample points on its triangles and count the share within 3 units of an
agreeing N64 triangle of each candidate bg file (candidates pre-filtered by bounding box). Best pair per folder
is written; overlap > 0.90 = verified. All paths are arguments. Needs numpy.
"""
import os, sys, csv, argparse
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xbla_spatial as S

def edges(T):
    e=np.stack([np.linalg.norm(T[:,1]-T[:,0],axis=1),np.linalg.norm(T[:,2]-T[:,1],axis=1),np.linalg.norm(T[:,0]-T[:,2],axis=1)],1)
    return np.sort(e,1)
def coarse(Tx, Tn, K=300):
    """Uniform scale s and translation t with x = s*n + t, from triangle edge-length signatures (x=XBLA, n=N64)."""
    vx, vn = Tx.reshape(-1, 3), Tn.reshape(-1, 3)
    ext = (vx.max(0) - vx.min(0)) / np.maximum(vn.max(0) - vn.min(0), 1e-9)
    sb = float(np.median(ext))
    _, A = S.tri_normals(Tx); i = np.argsort(-A)[:K]
    ex = edges(Tx[i]); cx = Tx[i].mean(1)
    en = edges(Tn); cn = Tn.mean(1)
    ok = en[:, 0] > 0.5
    r = ex[:, None, :] / np.maximum(en[None, :, :], 1e-9)
    good = (r.max(2) / r.min(2) < 1.012) & ok[None, :] & (ex[:, None, 0] > 0.5)
    good &= (np.abs(r.mean(2) / sb - 1) < 0.3)
    xi, ni = np.nonzero(good)
    if len(xi) == 0: return None
    s = r[xi, ni].mean(1)
    b = np.exp(np.arange(np.log(sb * 0.7), np.log(sb * 1.3), 0.003))
    h, b = np.histogram(s, bins=b); k = h.argmax(); s0 = float(np.sqrt(b[k] * b[k + 1]))
    m = np.abs(s / s0 - 1) < 0.008
    if not m.any(): return None
    t = cx[xi[m]] - s[m, None] * cn[ni[m]]
    q = np.round(t / 10).astype(int)
    u, c = np.unique(q, axis=0, return_counts=True); j = c.argmax()
    t0 = u[j] * 10.0
    mm = (np.abs(t - t0) < 25).all(1)
    return s0, t0, int(c[j]), int(m.sum()), float(np.median(s[m][mm])), np.median(t[mm], axis=0)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--repo', required=True, help='port checkout with data/ge007.ntsc-final.z64')
    ap.add_argument('--dump', required=True, help='Bean/files')
    ap.add_argument('--out', required=True, help='xbla_levels.csv')
    ap.add_argument('--cache', required=True, help='scratch dir for npz triangle caches')
    ap.add_argument('--n', type=int, default=3000, help='sample points per pair')
    a = ap.parse_args()
    os.makedirs(a.cache, exist_ok=True)
    sys.path.insert(0, os.path.join(a.repo, 'tools_pc'))
    import contextlib, io
    cwd = os.getcwd(); os.chdir(a.repo); sys.argv = ['', 'ntsc-final']
    with contextlib.redirect_stdout(io.StringIO()):
        import d43_emit as m
    os.chdir(cwd)
    bgs = sorted(k for k in m.fl_by_base if k.startswith('bg_') and k.endswith('_all_p'))
    n64 = {}
    for b in bgs:
        lv = b[3:-6]; f = os.path.join(a.cache, 'n64_%s.npz' % lv)
        if os.path.exists(f): d = np.load(f); T, X = d['T'], d['X']
        else:
            try: T, X, _ = S.n64_triangles(a.repo, lv)
            except Exception: T = np.zeros((0, 3, 3)); X = np.zeros(0, int)
            np.savez(f, T=T, X=X)
        if len(T) > 100: n64[b] = (T, X)
    xb = {}
    root = os.path.join(a.dump, 'original', 'background')
    for d in sorted(os.listdir(root)):
        p = os.path.join(root, d, 'default.bin')
        if d.endswith('_hits') or not os.path.exists(p): continue
        T, X, nt = S.xbla_triangles(p)
        if len(T): xb[d] = T
    rng = np.random.default_rng(1)
    res = {}
    for d, T in xb.items():
        N, A = S.tri_normals(T); good = A > 1e-3
        T = T[good]; N = N[good]
        sel = rng.choice(len(T), min(a.n, len(T)), replace=False)
        P = S.samples(T[sel])[::4][:a.n]; Nn = N[sel][:len(P)]
        cl = []
        for b, (T6, X6) in n64.items():
            if not 0.4 < len(T6) / len(T) < 2.5: continue
            c = coarse(T, T6, 150)
            if c is None or c[2] < 15 or np.abs(c[5]).max() > 60: continue
            cl.append((c[2], b, c))
        cl.sort(key=lambda x: -x[0])
        for _, b, c in cl[:2]:
            T6 = n64[b][0]
            def ov(s):
                r, _ = S.Grid(T6 * s, cell=256.0 * max(1.0, s / 2)).nearest(P, Nn, 3.0)
                return float((r >= 0).mean())
            s0 = float(c[4]); best = (ov(s0), s0)
            for step, n in ((0.001, 6), (0.0001, 6)):
                c0 = best[1]
                for k in range(-n, n + 1):
                    s = c0 * (1 + k * step); v = ov(s)
                    if v > best[0]: best = (v, s)
            res[(d, b)] = best
        print(d, [(b, c[2]) for _, b, c in cl[:3]], flush=True)
    rows = []
    for d in sorted(xb):
        c = sorted(((v[0], b, v[1]) for (dd, b), v in res.items() if dd == d), reverse=True)
        if c: rows.append((d, c[0][1], c[0][0], len(n64[c[0][1]][0]), len(xb[d]), c[1][1] + ':%.2f' % c[1][0] if len(c) > 1 else '', c[0][2]))
        else: rows.append((d, '', 0.0, 0, len(xb[d]), '', 0.0))
    with open(a.out, 'w', newline='') as f:
        w = csv.writer(f); w.writerow('xbla_dir,n64_bg,scale,overlap,n64_tris,xbla_tris,status,runner_up'.split(','))
        for d, b, v, n6, nx, ru, sc in rows:
            w.writerow([d, b, '%.4f' % sc, '%.3f' % v, n6, nx, 'verified' if v > 0.9 else 'FAIL', ru])
            print(d, b, '%.4f' % sc, '%.3f' % v, n6, nx, ru)
main()
