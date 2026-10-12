"""Differential check: the XBLA runtime route's rooms vs the offline emit's.

Both routes end in GoldenEye room display lists. This walks both with one
RSP-style state machine and, per triangle, records the world position, the
picture (ordinal), UVs in picture space, vertex colours and the draw state
in effect (othermode-H fields, render mode, alpha compare, combiner,
G_TEXTURE, cull, depth bias). Triangles are matched by world position (the
two routes deal triangles to rooms by different rules) and the differences
are ranked by how many triangles they touch. A field never set inside the
room's list is 'unset' (inherited from whatever drew before: a defect).

Runtime side: GE_XBROOMSDUMP=<file> (port/src/xblalevelgame.c dumpRooms).
Offline side: the emitted bg seg in a pccg dir + the emit log's
'ordinal N -> slot S' lines. N64-kept triangles (no slot) are left out.
The runtime binds pictures bottom row first and turns v over (Dab); the
offline emit (no --flipv/--flipimg) does neither: both are compared in
picture space (v from the top).

Usage: python xbroomdiff.py --runtime rt.xbrd --pccg <pccg dir> --emitlog emit.log
       [--seg bg/bg_dam_all_p.seg] [--offline-flipv]
   or: python xbroomdiff.py --runtime rt.xbrd --mesh <level default.bin> --uvscale N [--scale S]
       (a level the offline route never emitted: against the XBLA mesh, no draw state)
"""
import argparse, collections, os, re, struct, sys

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, 'xbla_rooms'))
sys.path.insert(0, here)
from seg import Seg, read_manifest, inflate  # noqa: E402

H_FIELDS = {'cycle': (20, 2), 'persp': (19, 1), 'detail': (17, 2), 'lod': (16, 1), 'tlut': (14, 2), 'filter': (12, 2)}
UV_TOL = 1.0 / 64.0


class State:
    def __init__(s):
        s.h = 0; s.hset = 0
        s.l = 0; s.lset = 0
        s.cc = None; s.tex = None; s.geom = 0; s.geomset = 0; s.bias = 0; s.pic = None

    def snapshot(s):
        d = {}
        for k, (sh, ln) in H_FIELDS.items():
            m = ((1 << ln) - 1) << sh
            d[k] = (s.h & m) >> sh if (s.hset & m) == m else 'unset'
        rm = 0xFFFFFFF8
        d['rendermode'] = '%08x' % (s.l & rm) if (s.lset & rm) == rm else 'unset'
        d['alphacmp'] = s.l & 3 if (s.lset & 3) == 3 else 'unset'
        d['combiner'] = 'unset' if s.cc is None else '%06x:%08x' % s.cc
        d['texture'] = 'unset' if s.tex is None else '%04x:%08x' % s.tex
        d['cull'] = (s.geom & 0x3000) >> 12 if (s.geomset & 0x3000) == 0x3000 else 'unset'
        d['bias'] = s.bias
        return d


def walk(words, vtx, vfmt, pos, pic_of, flipv, out, room):
    """words: [(w0, w1)] 32-bit w0, full w1; vtx: bytes; vfmt: struct fmt for one Vtx."""
    st = State()
    buf = [None] * 64
    for w0, w1 in words:
        op = (w0 >> 24) & 0xFF
        if op == 0xB8:
            break
        if op in (0xBA, 0xB9):
            sh, ln = (w0 >> 8) & 0xFF, w0 & 0xFF
            m = ((1 << ln) - 1) << sh
            if op == 0xBA:
                st.h = (st.h & ~m) | (w1 & m); st.hset |= m
            else:
                st.l = (st.l & ~m) | (w1 & m); st.lset |= m
        elif op == 0xFC:
            st.cc = (w0 & 0xFFFFFF, w1 & 0xFFFFFFFF)
        elif op == 0xBB:
            st.tex = (w0 & 0xFFFF, w1 & 0xFFFFFFFF)
        elif op == 0xB6:
            st.geom &= ~w1; st.geomset |= w1
        elif op == 0xB7:
            st.geom |= w1; st.geomset |= w1
        elif op == 0x48:
            st.bias = w1
        elif op in (0xC0, 0xFD):
            p = pic_of(op, w1)
            if p is not None:
                st.pic = p
        elif op == 0x04:
            par = (w0 >> 16) & 0xFF
            n, v0 = (par >> 4) + 1, par & 15
            o = w1 & 0xFFFFFF
            for j in range(n):
                x, y, z, _f, s_, t_, r, g, b, a = struct.unpack_from(vfmt, vtx, o + 16 * j)
                buf[v0 + j] = ((x + pos[0], y + pos[1], z + pos[2]), (s_, t_), (r, g, b, a))
        elif op == 0xB1:
            tr = [((w1 >> 0) & 15, (w1 >> 4) & 15, w0 & 15), ((w1 >> 8) & 15, (w1 >> 12) & 15, (w0 >> 4) & 15),
                  ((w1 >> 16) & 15, (w1 >> 20) & 15, (w0 >> 8) & 15), ((w1 >> 24) & 15, (w1 >> 28) & 15, (w0 >> 12) & 15)]
            for a_, b_, c_ in tr:
                if a_ == b_ == c_ == 0:
                    continue
                vs = (buf[a_], buf[b_], buf[c_])
                if None in vs or st.pic is None:
                    continue
                uv = []
                for _p, (s_, t_), _c in vs:
                    u = s_ / 1024.0
                    v = (-t_ if flipv else t_) / 1024.0
                    uv.append((u, v))
                out.append(dict(room=room, pos=[v[0] for v in vs], uv=uv, col=[v[2] for v in vs],
                                pic=st.pic, state=st.snapshot()))


def load_runtime(path):
    d = open(path, 'rb').read()
    magic, ver, nrooms, npics = struct.unpack_from('<4I', d, 0)
    assert magic == 0x44524258 and ver == 1, 'not an XBRD v1 dump'
    o = 16
    stand = {}
    for _ in range(npics):
        a, t = struct.unpack_from('<Qi', d, o); o += 12
        if a:
            stand[a] = t
    tris = []
    for _ in range(nrooms):
        r = struct.unpack_from('<i', d, o)[0]; o += 4
        pos = struct.unpack_from('<3f', d, o); o += 12
        nv, npri, nsec = struct.unpack_from('<3I', d, o); o += 12
        vtx = d[o:o + 16 * nv]; o += 16 * nv
        lists = []
        for n in (npri, nsec):
            ws = []
            for k in range(n):
                w0, w1 = struct.unpack_from('<QQ', d, o + 16 * k)
                ws.append((w0 & 0xFFFFFFFF, w1))
            o += 16 * n
            lists.append(ws)
        pic_of = lambda op, w1: stand.get(w1) if op == 0xFD else None
        for ws in lists:
            walk(ws, vtx, '<hhhHhhBBBB', pos, pic_of, True, tris, r)
    return tris


def load_offline(pccg, segname, emitlog, flipv):
    slot_ord = {}
    for line in open(emitlog, encoding='utf-8', errors='replace'):
        m = re.match(r'ordinal (\d+) -> slot (\d+)', line)
        if m:
            slot_ord[int(m.group(2))] = int(m.group(1))
        m = re.match(r'water picture: ordinal (\d+) .*-> texnum (\d+)', line)
        if m:
            slot_ord[int(m.group(2))] = int(m.group(1))
    man = read_manifest(os.path.join(pccg, 'manifest.csv'))
    off, size = man[segname]
    with open(os.path.join(pccg, 'pccg.bin'), 'rb') as f:
        f.seek(off)
        seg = Seg(f.read(size))
    pic_of = lambda op, w1: slot_ord.get(w1 & 0xFFF) if op == 0xC0 else None
    tris = []
    for i, (p, pr, se, pos) in enumerate(seg.rooms):
        if i == 0 or not p or i == len(seg.rooms) - 1:
            continue
        vtx = inflate(seg.d, p)
        for blob in (pr, se):
            if not blob:
                continue
            g = inflate(seg.d, blob)
            ws = [struct.unpack_from('>II', g, k * 8) for k in range(len(g) // 8)]
            walk(ws, vtx, '>hhhHhhBBBB', pos, pic_of, flipv, tris, i)
    return tris


def load_mesh(path, uvscale, scale):
    """The source side for a level the offline route never emitted: the XBLA
    mesh itself (water included, as the runtime's XBMESH_WATER walk), placed
    by the level row's scale. No draw state (the mesh has none)."""
    from mesh import xbla_mesh
    P, UV, COL, ORD = xbla_mesh(path, uvscale=uvscale, water=[])[:4]
    return [dict(room=-1, pos=[tuple(float(c) * scale for c in P[i][v]) for v in range(3)],
                 uv=[tuple(float(c) for c in UV[i][v]) for v in range(3)],
                 col=[tuple(int(c) for c in COL[i][v]) for v in range(3)], pic=int(ORD[i]), state=None)
            for i in range(len(P))]


def key(t):
    return tuple(sorted(tuple(int(round(c / 2.0)) for c in p) for p in t['pos']))


def cell(t):
    return tuple(int(sum(p[k] for p in t['pos']) / 3.0 // 64) for k in range(3))


def frac_uv(t, order):
    """UVs in vertex order `order`, relative to the first vertex's whole repeat."""
    u0, v0 = t['uv'][order[0]]
    bu, bv = u0 - (u0 % 1.0), v0 - (v0 % 1.0)
    return [(t['uv'][i][0] - bu, t['uv'][i][1] - bv) for i in order]


PERMS = [(0, 1, 2), (0, 2, 1), (1, 0, 2), (1, 2, 0), (2, 0, 1), (2, 1, 0)]


def fit(a, b):
    """(squared distance, permutation): b's vertices in a's vertex order, best of six."""
    best = None
    for pm in PERMS:
        d = sum((a['pos'][i][k] - b['pos'][pm[i]][k]) ** 2 for i in range(3) for k in range(3))
        if best is None or d < best[0]:
            best = (d, list(pm))
    return best


def vorder(a, b):
    """For each vertex of a, the index of b's vertex at the same place."""
    return fit(a, b)[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--runtime', required=True)
    ap.add_argument('--pccg')
    ap.add_argument('--emitlog')
    ap.add_argument('--seg', default='bg/bg_dam_all_p.seg')
    ap.add_argument('--offline-flipv', action='store_true')
    ap.add_argument('--mesh', help='compare against the XBLA mesh (default.bin) instead of an offline emit')
    ap.add_argument('--uvscale', type=float, help='--mesh: the level UV scale (Dam 128, Facility 256)')
    ap.add_argument('--scale', type=float, default=1.0, help='--mesh: the level row scale (xblalevelgame.c s_rows)')
    a = ap.parse_args()

    rt = load_runtime(a.runtime)
    if a.mesh:
        if not a.uvscale:
            ap.error('--mesh needs --uvscale')
        of = load_mesh(a.mesh, a.uvscale, a.scale)
        print('runtime: %d textured tris; mesh: %d' % (len(rt), len(of)))
    else:
        if not (a.pccg and a.emitlog):
            ap.error('--pccg and --emitlog (or --mesh)')
        of = load_offline(a.pccg, a.seg, a.emitlog, a.offline_flipv)
        print('runtime: %d textured tris; offline: %d (XBLA slot pictures only)' % (len(rt), len(of)))

    matched, unmatched = match(rt, of)
    print('matched %d of %d runtime tris by position (%d unmatched)' % (len(matched), len(rt), len(unmatched)))
    if not matched:
        return
    report(matched)


def match(rt, of):
    """[(runtime tri, offline tri)], [unmatched runtime tris]"""
    idx = collections.defaultdict(list)
    for t in of:
        idx[key(t)].append(t)
    # A vertex rounded one unit apart lands in the neighbouring key bucket
    # (the c/2 quantisation edge), so a key miss falls back to the offline
    # triangles whose centroid shares a 64-unit cell or a neighbouring one.
    cells = collections.defaultdict(list)
    for t in of:
        cells[cell(t)].append(t)
    matched, unmatched = [], []
    for t in rt:
        c = idx.get(key(t))
        if not c:
            cx, cy, cz = cell(t)
            c = [o for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1)
                 for o in cells.get((cx + dx, cy + dy, cz + dz), ())]
        # same place to within the decal lift (2 units) + rounding, per vertex
        c = [o for o in c if fit(t, o)[0] <= 3 * 3.0 ** 2]
        # an overlay and its base share a place: prefer the same picture
        same = [o for o in c if o['pic'] == t['pic']]
        if same or c:
            matched.append((t, min(same or c, key=lambda o: fit(t, o)[0])))
        else:
            unmatched.append(t)
    return matched, unmatched


def report(matched):
    npic = sum(1 for r, o in matched if r['pic'] != o['pic'])
    print('\npicture differs: %d (%.1f%%)' % (npic, 100.0 * npic / len(matched)))

    nuv, scales = 0, collections.Counter()
    for r, o in matched:
        order = vorder(o, r)
        ru = frac_uv(r, order)
        ou = frac_uv(o, [0, 1, 2])
        if any(abs(ru[i][0] - ou[i][0]) > UV_TOL or abs(ru[i][1] - ou[i][1]) > UV_TOL for i in range(3)):
            nuv += 1
            du_r = ru[1][0] - ru[0][0]; du_o = ou[1][0] - ou[0][0]
            if abs(du_r) > 1e-4:
                scales[round(du_o / du_r, 2)] += 1
    print('uv differs (> 1/64 repeat): %d (%.1f%%); offline/runtime du ratio, top: %s'
          % (nuv, 100.0 * nuv / len(matched), scales.most_common(4)))

    ncol = sum(1 for r, o in matched
               if max(abs(r['col'][i][k] - o['col'][j][k]) for i, j in enumerate(vorder(r, o)) for k in range(4)) > 2)
    print('vertex colour differs (> 2): %d (%.1f%%)' % (ncol, 100.0 * ncol / len(matched)))

    if matched[0][1]['state'] is None:
        return
    print('\ndraw state, field by field (runtime vs offline), most triangles first:')
    rows = []
    for f in matched[0][0]['state']:
        diff = collections.Counter((str(r['state'][f]), str(o['state'][f])) for r, o in matched
                                   if r['state'][f] != o['state'][f])
        n = sum(diff.values())
        if n:
            rows.append((n, f, diff.most_common(3)))
    for n, f, top in sorted(rows, reverse=True):
        print('  %-10s %6d (%.1f%%)  top: %s' % (f, n, 100.0 * n / len(matched),
                                                 ', '.join('rt %s / off %s x%d' % (x, y, c) for (x, y), c in top)))
    if not rows:
        print('  none')


if __name__ == '__main__':
    main()
