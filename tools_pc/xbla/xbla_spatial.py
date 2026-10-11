#!/usr/bin/env python3
"""XBLA -> N64 texnum mapping by GEOMETRY (spatial voting). Dam spike.

n64 : walk the ROM's bg room display lists -> (3 world vertices, texnum) per triangle.
xbla: walk the Bean rendergraph (0x2d material, 0x2e vertex buffer, 0x01 draw) -> per
      triangle (3 vertices, texture index in the file's texture list).
align / vote: see docs/dev/XBLA-TEXTURES.md "Spatial voting".
All paths are arguments. Needs numpy (+scipy for the KD-tree).
"""
import os, sys, struct, zlib, argparse
import numpy as np

# ---------------------------------------------------------------- N64 side
def n64_triangles(repo, level='dam', region='ntsc-final'):
    """Return (tris[N,3,3] float, texnum[N], room[N]). `repo` = main port checkout (has data/*.z64)."""
    sys.path.insert(0, os.path.join(repo, 'tools_pc'))
    cwd = os.getcwd(); os.chdir(repo)
    try:
        import bg_gdl_census as c
        d = c.load_rom_file('bg_%s_all_p' % level, region)
        rooms, _ = c.read_rooms(d)
        T, X, R = [], [], []
        for i in range(1, len(rooms)):
            point, pri, sec, pos = rooms[i]
            if not point: continue
            vtx = inf(d, c.seg_off(point))
            if vtx is None: continue
            csz_pri, csz_sec = c.blob_sizes(rooms, i)
            for off_raw, csz in ((pri, csz_pri), (sec, csz_sec)):
                if not off_raw or csz <= 2: continue
                g = inf(d, c.seg_off(off_raw))
                if g is None: continue
                walk(g, vtx, i, T, X, R, pos)
    finally:
        os.chdir(cwd)
    return np.array(T, float).reshape(-1, 3, 3), np.array(X, int), np.array(R, int)

def inf(d, off):
    try: return zlib.decompressobj(-15).decompress(d[off + 2:])
    except zlib.error: return None

def walk(g, vtx, room, T, X, R, pos):
    buf = [None] * 64
    tex = -1
    for k in range(len(g) // 8):
        w0, w1 = struct.unpack_from('>II', g, k * 8)
        op = w0 >> 24
        if op == 0xC0: tex = w1 & 0xFFF
        elif op == 0xB8: break
        elif op == 0x04:
            par = (w0 >> 16) & 0xFF; n = (par >> 4) + 1; v0 = par & 15
            o = w1 & 0xFFFFFF
            for j in range(n):
                x, y, z = struct.unpack_from('>hhh', vtx, o + 16 * j)
                buf[v0 + j] = (x + pos[0], y + pos[1], z + pos[2])  # room-local -> world
        elif op == 0xB1:
            ids = [(w0 & 15, w1 & 15, (w1 >> 4) & 15), ((w0 >> 4) & 15, (w1 >> 8) & 15, (w1 >> 12) & 15),
                   ((w0 >> 8) & 15, (w1 >> 16) & 15, (w1 >> 20) & 15), ((w0 >> 12) & 15, (w1 >> 24) & 15, (w1 >> 28) & 15)]
            # per gSP4Triangles: tri n = (xn, yn, zn)
            tr = [((w1 >> 0) & 15, (w1 >> 4) & 15, w0 & 15), ((w1 >> 8) & 15, (w1 >> 12) & 15, (w0 >> 4) & 15),
                  ((w1 >> 16) & 15, (w1 >> 20) & 15, (w0 >> 8) & 15), ((w1 >> 24) & 15, (w1 >> 28) & 15, (w0 >> 12) & 15)]
            for a, b, cc in tr:
                if a == b == cc == 0: continue
                if buf[a] and buf[b] and buf[cc]:
                    T.append((buf[a], buf[b], buf[cc])); X.append(tex); R.append(room)

# ---------------------------------------------------------------- XBLA side
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from caff import Caff
import x360tex

def _pool(c, sect):
    """The unnamed pool blob of a section ('.gpu', '.data', '.stream'): first record of that section."""
    for i in range(len(c.files)):
        if c.sect_name(i) == sect:
            return c.blob(i)
    return b''

def xbla_triangles(path):
    """Return (tris[N,3,3] float, tex[N] ordinal or -1, ntex). Rendergraph walk (format: Dab's ge-bean.md)."""
    c = Caff(path)
    data, gpu, st = _pool(c, '.data'), _pool(c, '.gpu'), _pool(c, '.stream')
    ntex = sum(1 for _ in x360tex.read_textures(c))
    ub = lambda b, o: struct.unpack('>I', b[o:o + 4])[0]
    # index-buffer rows {obj, gpu off, byte size, kind 1=u16 / 6=u32}, found by shape, first wins
    ibs = {}
    for o in range(0, len(data) - 16, 4):
        obj, off, size, kind = struct.unpack('>IIII', data[o:o + 16])
        w = 4 if kind == 6 else 2
        if kind not in (1, 6) or size == 0 or size % w or off + size > len(gpu) or obj >= len(data):
            continue
        ibs.setdefault(obj, (off, size, w))
    end = min(ub(st, 4), len(st)); pc = 0x24; vb = 0; tex = -1
    T, X = [], []
    vbcache = {}
    def getvb(desc):
        if desc in vbcache: return vbcache[desc]
        r = None
        if desc + 16 <= len(data):
            stride, off, size = ub(data, desc), ub(data, desc + 8), ub(data, desc + 12)
            if stride >= 16 and off + size <= len(gpu) and stride != 36:
                n = size // stride
                a = np.frombuffer(gpu, dtype='>f4', count=n * stride // 4, offset=off).reshape(n, stride // 4)[:, :3].astype(np.float64)
                r = a
        vbcache[desc] = r
        return r
    inst = -1; steps = 0
    while pc + 4 <= end and steps < 200000:
        steps += 1
        tag = ub(st, pc); size, typ = tag >> 16, (tag >> 8) & 0xff
        if size < 4 or pc + size > len(st): break
        if typ == 0x16: pc = ub(st, pc + 8); continue
        if typ == 0x19: pc = ub(st, pc + 4); continue
        if typ == 0x1d: break
        if typ == 0x17 and size >= 12 and ub(st, pc + 4) == 2: pc = ub(st, pc + 8); continue
        if typ == 0x2e and size >= 12: vb = ub(st, pc + 8)
        elif typ == 0x21: inst = 1
        elif typ == 0x25: inst = -1
        elif typ == 0x2d and size >= 20:
            cnt = (size - 12) // 8
            vals = [ub(st, pc + 12 + 8 * k) for k in range(cnt)]
            where = [ub(st, pc + 16 + 8 * k) for k in range(cnt)]
            # primary picture: GE 4-sampler shape -> slot 3, else the last texture slot's first (refined later)
            tex = vals[3] if cnt == 4 and vals[3] < ntex else (vals[0] if vals else -1)
            mat = vals
        elif typ in (0x01, 0x30) and size >= 16 and inst < 0:
            prim, count, ib = ub(st, pc + 4), ub(st, pc + 8), ub(st, pc + 12)
            v = getvb(vb); row = ibs.get(ib)
            if v is not None and row and count >= 3 and count * row[2] <= row[1]:
                off, _, w = row
                idx = np.frombuffer(gpu, dtype='>u4' if w == 4 else '>u2', count=count, offset=off).astype(np.int64)
                if prim == 4: tri = idx[:count // 3 * 3].reshape(-1, 3)
                elif prim == 13:
                    q = idx[:count // 4 * 4].reshape(-1, 4); tri = np.concatenate([q[:, [0, 1, 2]], q[:, [0, 2, 3]]])
                elif prim == 5: tri = np.stack([np.full(count - 2, idx[0]), idx[1:-1], idx[2:]], 1)
                else: tri = np.zeros((0, 3), np.int64)
                if len(tri):
                    tri = tri[(tri < len(v)).all(1)]
                    P = v[tri]
                    ok = np.isfinite(P).all((1, 2)) & (np.abs(P) < 1e8).all((1, 2))
                    P = P[ok]
                    T.append(P); X.append(np.full(len(P), tex if 0 <= tex < ntex else -1))
        pc += size
    return (np.concatenate(T) if T else np.zeros((0, 3, 3))), (np.concatenate(X) if X else np.zeros(0, int)), ntex

# ---------------------------------------------------------------- geometry
def tri_normals(T):
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    a = np.linalg.norm(n, axis=1)
    return n / np.maximum(a, 1e-12)[:, None], a / 2

def closest_pts(P, A, B, C):
    """Closest point on triangles (A,B,C) [k,3] to each of P [m,3] -> dist [m,k]. Ericson 5.1.5, vectorised."""
    P = P[:, None, :]
    ab, ac = B - A, C - A
    ap = P - A
    d1 = (ab * ap).sum(-1); d2 = (ac * ap).sum(-1)
    bp = P - B; d3 = (ab * bp).sum(-1); d4 = (ac * bp).sum(-1)
    cp = P - C; d5 = (ab * cp).sum(-1); d6 = (ac * cp).sum(-1)
    vc = d1 * d4 - d3 * d2; vb = d5 * d2 - d1 * d6; va = d3 * d6 - d5 * d4
    den = va + vb + vc
    den = np.where(np.abs(den) < 1e-12, 1e-12, den)
    v = vb / den; w = vc / den
    # interior projection
    Q = A + ab * v[..., None] + ac * w[..., None]
    out = np.linalg.norm(P - Q, axis=-1)
    inside = (va >= 0) & (vb >= 0) & (vc >= 0)
    if inside.all(): return out
    # edges / vertices: sample-clamp fallback via segment distances
    def seg(P_, S, E):
        d = E - S; t = ((P_ - S) * d).sum(-1) / np.maximum((d * d).sum(-1), 1e-12)
        t = np.clip(t, 0, 1)
        return np.linalg.norm(P_ - (S + d * t[..., None]), axis=-1)
    e = np.minimum(np.minimum(seg(P, A, B), seg(P, B, C)), seg(P, C, A))
    return np.where(inside, out, e)

class Grid:
    def __init__(self, T, cell=256.0, pad=6.0):
        self.T, self.cell, self.pad = T, cell, pad
        self.N, self.area = tri_normals(T)
        lo = T.min(1) - pad; hi = T.max(1) + pad
        self.cells = {}
        i0 = np.floor(lo / cell).astype(int); i1 = np.floor(hi / cell).astype(int)
        for k in range(len(T)):
            for x in range(i0[k, 0], i1[k, 0] + 1):
                for y in range(i0[k, 1], i1[k, 1] + 1):
                    for z in range(i0[k, 2], i1[k, 2] + 1):
                        self.cells.setdefault((x, y, z), []).append(k)
        self.cells = {k: np.array(v) for k, v in self.cells.items()}

    def nearest(self, P, nrm, thr, ndot=0.7):
        """For each sample point: nearest triangle (normal agreeing |dot|>=ndot) within thr, else -1."""
        res = np.full(len(P), -1); dist = np.full(len(P), np.inf)
        ci = np.floor(P / self.cell).astype(int)
        key = ci[:, 0] * 73856093 ^ ci[:, 1] * 19349663 ^ ci[:, 2] * 83492791
        order = np.argsort(key, kind='stable')
        s = 0
        while s < len(order):
            e = s
            while e < len(order) and key[order[e]] == key[order[s]]: e += 1
            q = order[s:e]; s = e
            cand = self.cells.get(tuple(ci[q[0]]))
            if cand is None: continue
            Tc = self.T[cand]
            for b in range(0, len(q), 256):
                qq = q[b:b + 256]
                D = closest_pts(P[qq], Tc[:, 0], Tc[:, 1], Tc[:, 2])
                agree = np.abs(nrm[qq] @ self.N[cand].T) >= ndot
                D = np.where(agree, D, np.inf)
                j = D.argmin(1); d = D[np.arange(len(qq)), j]
                good = d <= thr
                res[qq[good]] = cand[j[good]]; dist[qq] = d
        return res, dist

def _all_hits(g, P, nrm, thr, ndot, texid, ntx):
    """Per sample: boolean [m, ntx] -- which N64 texnums have ANY agreeing triangle within thr (coplanar decals count)."""
    hit = np.zeros((len(P), ntx), bool)
    ci = np.floor(P / g.cell).astype(int)
    key = ci[:, 0] * 73856093 ^ ci[:, 1] * 19349663 ^ ci[:, 2] * 83492791
    order = np.argsort(key, kind='stable'); s = 0
    while s < len(order):
        e = s
        while e < len(order) and key[order[e]] == key[order[s]]: e += 1
        q = order[s:e]; s = e
        cand = g.cells.get(tuple(ci[q[0]]))
        if cand is None: continue
        Tc = g.T[cand]
        for b in range(0, len(q), 256):
            qq = q[b:b + 256]
            D = closest_pts(P[qq], Tc[:, 0], Tc[:, 1], Tc[:, 2])
            ok = (D <= thr) & (np.abs(nrm[qq] @ g.N[cand].T) >= ndot)
            for j in np.nonzero(ok.any(0))[0]:
                hit[qq[ok[:, j]], texid[cand[j]]] = True
    return hit

BARY = np.array([[1/3, 1/3, 1/3], [.6, .2, .2], [.2, .6, .2], [.2, .2, .6]])

def samples(T):
    P = (T[:, None, :, :] * BARY[None, :, :, None]).sum(2)   # [n,4,3]
    return P.reshape(-1, 3)

# ---------------------------------------------------------------- voting
def vote(g, X64, T, X, thr=3.0, ndot=0.7):
    """Per XBLA texture ordinal: {ordinal: dict(votes={texnum: area}, total, matched)}."""
    N, A = tri_normals(T)
    good = A > 1e-3
    T, X, N, A = T[good], X[good], N[good], A[good]
    P = samples(T); Nn = np.repeat(N, len(BARY), 0)
    r, d = g.nearest(P, Nn, thr, ndot)
    out = {}
    w = np.repeat(A / len(BARY), len(BARY)); xo = np.repeat(X, len(BARY))
    for o in np.unique(xo):
        m = xo == o
        votes = {}
        for tn, wt in zip(X64[r[m & (r >= 0)]], w[m & (r >= 0)]):
            votes[int(tn)] = votes.get(int(tn), 0.0) + wt
        out[int(o)] = dict(votes=votes, total=float(w[m].sum()), matched=float(sum(votes.values())), tris=int(m.sum() // len(BARY)))
    return out

def vote_all(g, X64, T, X, thr=3.0, ndot=0.7):
    """Like vote() but every coplanar N64 triangle within thr votes for its texnum (decals), and the winner is
    chosen by IoU = V / (A_ord + A_tex - V), V = XBLA area of the ordinal covered by that texnum's triangles,
    A_tex = the texnum's total N64 area. votes[t] holds IoU*1e6 so winners() ranks by it; 'rec' is V/A_ord."""
    N, A = tri_normals(T); good = A > 1e-3
    T, X, N, A = T[good], X[good], N[good], A[good]
    tex_u, texid = np.unique(X64, return_inverse=True)
    _, a64 = tri_normals(g.T)
    A_tex = np.bincount(texid, weights=a64, minlength=len(tex_u))
    P = samples(T); Nn = np.repeat(N, len(BARY), 0)
    hit = _all_hits(g, P, Nn, thr, ndot, texid, len(tex_u))
    w = np.repeat(A / len(BARY), len(BARY)); xo = np.repeat(X, len(BARY))
    out = {}
    for o in np.unique(xo):
        m = xo == o
        V = (hit[m] * w[m, None]).sum(0); Ao = w[m].sum()
        iou = V / np.maximum(Ao + A_tex - V, 1e-9)
        votes = {int(tex_u[j]): float(iou[j]) * 1e6 for j in np.nonzero(V > 0)[0]}
        rec = {int(tex_u[j]): float(V[j] / Ao) for j in np.nonzero(V > 0)[0]}
        prec = {int(tex_u[j]): float(V[j] / max(A_tex[j], 1e-9)) for j in np.nonzero(V > 0)[0]}
        out[int(o)] = dict(votes=votes, rec=rec, prec=prec, total=float(Ao), matched=float(V.max()) if len(V) else 0.0, tris=int(m.sum() // len(BARY)))
    return out

def winners(res, min_share=0.0):
    rows = []
    for o, v in res.items():
        s = sorted(v['votes'].items(), key=lambda kv: -kv[1])
        if not s:
            rows.append((o, None, 0, 0, 0, v['matched'] / max(v['total'], 1e-9), v['tris'], [])); continue
        top, sec = s[0][1], (s[1][1] if len(s) > 1 else 0.0)
        if 'rec' in v:
            rows.append((o, s[0][0], top / 1e6, (top - sec) / 1e6, top, v['rec'][s[0][0]], v['tris'], [(k, x / 1e6) for k, x in s[:3]])); continue
        rows.append((o, s[0][0], top / v['matched'], (top - sec) / v['matched'], top, v['matched'] / max(v['total'], 1e-9), v['tris'], s[:3]))
    return rows

# ---------------------------------------------------------------- driver
def main():
    import csv, re, collections
    ap = argparse.ArgumentParser(description='spatial-voting XBLA texture -> N64 texnum mapper (per level)')
    ap.add_argument('--repo', required=True, help='port checkout that has data/ge007.<region>.z64')
    ap.add_argument('--dump', required=True, help='Bean/files directory')
    ap.add_argument('--cache', required=True, help='xbla_extract cache (index.csv gives the asset hash per ordinal)')
    ap.add_argument('--map', required=True, help='xbla_map.csv (phase-1 answers, for comparison)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--level', default='dam'); ap.add_argument('--bgdir', default='dam', help='XBLA background/<dir>')
    ap.add_argument('--thr', type=float, default=3.0)
    ap.add_argument('--method', choices=('nearest', 'iou'), default='iou', help='nearest-triangle area vote, or coplanar-aware IoU')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    T64, X64, R64 = n64_triangles(a.repo, a.level)
    k = X64 >= 0; T64, X64 = T64[k], X64[k]
    print('n64 triangles', len(T64), 'texnums', len(set(X64.tolist())))
    g = Grid(T64)
    hashes = {}
    for r in csv.DictReader(open(os.path.join(a.cache, 'index.csv'))):
        if r['rel'] == 'background/' + a.bgdir: hashes[(r['set'], int(r['ord']))] = r['hash']
    known = collections.defaultdict(lambda: collections.defaultdict(list))
    for r in csv.DictReader(open(a.map)):
        m = re.match(r'(original|new)/background/%s#(\d+):' % a.bgdir, r['asset'])
        if m: known[m.group(1)][int(m.group(2))].append((int(r['texnum']), r['method'], r['status']))
    for st in ('original', 'new'):
        T, X, ntex = xbla_triangles(os.path.join(a.dump, st, 'background', a.bgdir, 'default.bin'))
        res = (vote_all if a.method == 'iou' else vote)(g, X64, T, X, a.thr)
        W = winners(res)
        with open(os.path.join(a.out, '%s_%s_votes_%s.csv' % (a.level, st, a.method)), 'w', newline='') as f:
            w = csv.writer(f); w.writerow('ord hash winner share margin coverage tris top3 phase1'.split())
            for o, tn, share, margin, top, cov, tris, s3 in sorted(W):
                w.writerow([o, hashes.get((st, o), ''), tn, '%.3f' % share, '%.3f' % margin, '%.3f' % cov, tris,
                            ' '.join('%d:%.3g' % kv for kv in s3), ' '.join('%d%s%s' % (t, m, 'C' if s == 'confirmed' else 'k') for t, m, s in known[st].get(o, []))])
        print(st, 'triangles', len(T), 'ordinals with triangles', len(W), 'with a winner', sum(1 for x in W if x[1] is not None))
if __name__ == '__main__':
    main()
