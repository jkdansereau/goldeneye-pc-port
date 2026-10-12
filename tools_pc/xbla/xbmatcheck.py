"""Compare port/src/xblamat.c's passes against Dab's build(): the decal flags
against decals.mark_decals(), the opaque leaf's order against a pure-Python
compareTex(), and the fade count against the triFades() rule.
Usage: python xbmatcheck.py <default.bin> <uvscale> [path-to-exe].
Builds the exe with gcc (mingw64 on PATH) if not given.  Needs numpy, x360tex
and the xbla_rooms modules (this dir)."""
import os, subprocess, sys, tempfile
import functools

import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
sys.path.insert(0, os.path.join(here, 'xbla_rooms'))
import mesh
import x360tex
import caff

def mark_decals(P, COL, ORD, alpha_of):
    """decals.mark_decals, copied verbatim (float64)."""
    import collections
    from decals import CELL, MAX_CELLS, SHADE_APART, DECAL_DIST, DECAL_COS
    return _mark(P, COL, ORD, alpha_of, bb=False, culled=None)


def mark_decals_dab(P, COL, ORD, alpha_of, culled):
    """The same rule as Dab's markDecals(): it keeps back-to-back candidate
    pairs (cosang <= -DECAL_COS), skipping one where both triangles are
    culled (gebeanstage.c:1987, 2102) - the only rule Python's
    decals.mark_decals omits (it skips every back-facing pair), so the
    two differ on back-to-back decals.  culled: bool[N] (backed | fights)."""
    return _mark(P, COL, ORD, alpha_of, bb=True, culled=np.asarray(culled, bool))


def _mark(P, COL, ORD, alpha_of, bb, culled):
    import collections
    from decals import CELL, MAX_CELLS, SHADE_APART, DECAL_DIST, DECAL_COS

    n = len(P)
    P = np.asarray(P, np.float64)
    nn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    ln = np.linalg.norm(nn, axis=1)
    area = ln * 0.5
    valid = ln > 0
    N = np.zeros_like(nn); N[valid] = nn[valid] / ln[valid, None]
    shade = COL[:, :, :3].astype(np.float64).sum((1, 2)) / 9.0
    mid = P.mean(1)
    ordv = np.asarray(ORD)
    alpha = np.array([bool(alpha_of.get(int(o), False)) for o in ordv])
    lo = np.floor(P.min(1) / CELL).astype(np.int64); hi = np.floor(P.max(1) / CELL).astype(np.int64)
    grid = collections.defaultdict(list)
    for i in range(n):
        if not valid[i]: continue
        if int((hi[i] - lo[i] + 1).prod()) > MAX_CELLS: continue
        for x in range(int(lo[i, 0]), int(hi[i, 0]) + 1):
            for y in range(int(lo[i, 1]), int(hi[i, 1]) + 1):
                for z in range(int(lo[i, 2]), int(hi[i, 2]) + 1):
                    grid[(x, y, z)].append(i)
    grid = {k: np.array(v) for k, v in grid.items()}

    def _closest_d2(q, a, b, c):
        from decals import _closest_d2 as d2
        return d2(q, a, b, c)

    def flat_others(i, q):
        c = grid.get(tuple(np.floor(q / CELL).astype(np.int64)))
        if c is None: return []
        c = c[c != i]
        c = c[(ordv[c] != ordv[i]) | (np.abs(shade[c] - shade[i]) > SHADE_APART)]
        if not len(c): return []
        cos = N[c] @ N[i]
        if bb:
            # Dab: keep same-facing or back-to-back, drop the wedge between
            # and a back-to-back pair both drawn culled (not(culled[i] & culled[o]))
            c = c[(cos >= DECAL_COS) | ((cos <= -DECAL_COS) & (~culled[c] | ~culled[i]))]
        else:
            c = c[cos >= DECAL_COS]
        out = []
        for o in c:
            rel = P[i] - P[o, 0]
            if (np.abs(rel @ N[o]) <= DECAL_DIST).all() and _closest_d2(q, P[o, 0], P[o, 1], P[o, 2]) <= DECAL_DIST ** 2:
                out.append(int(o))
        return out

    covmemo = {}

    def covered(i):
        if i in covmemo: return covmemo[i]
        r = bool(flat_others(i, mid[i]))
        for k in range(3):
            if not r: break
            q = P[i, k] + (mid[i] - P[i, k]) * 0.1
            e = (P[i, k] + P[i, (k + 1) % 3]) * 0.5
            r = bool(flat_others(i, q)) and bool(flat_others(i, e + (mid[i] - e) * 0.1))
        covmemo[i] = r
        return r

    dec = np.zeros(n, bool)
    for i in range(n):
        if not valid[i]: continue
        for o in flat_others(i, mid[i]):
            fi, fo = covered(i), covered(o)
            if fi != fo: ok = fi
            elif alpha[i] != alpha[o]: ok = bool(alpha[i] > alpha[o])
            elif fi: ok = i > o
            elif area[i] < area[o] * 0.999: ok = True
            else: ok = area[i] <= area[o] * 1.001 and i > o
            if ok:
                dec[i] = True; break
    return dec


OPAQUE_ALPHA = 0xF0   # xblatex.c XBLATEX_OPAQUE_ALPHA: a texel at/above this is opaque
SOFT_PERCENT = 1      # xblatex.c XBLATEX_SOFT_PERCENT: < 1% opaque texels = soft


def pics(bin_, ORD):
    """The picture classes (Dab's xblatex.c rules, as emit.py's texinfo builds
    them without the GE-only water/bleed tweaks): the picture count and
    {ordinal: (alpha, soft, edgeOk, edgeFirst, edgeLast)}.  The picture index
    is the texture ordinal; an unreferenced picture stays zero."""
    c = caff.Caff(bin_)
    texs = list(x360tex.read_textures(c))
    ntex = len(texs)
    maxord = int(ORD[ORD >= 0].max()) if (ORD >= 0).any() else -1
    info = {}
    for o in sorted({int(x) for x in ORD[ORD >= 0].tolist()}):
        if o >= ntex or texs[o]['gpu'] is None:
            continue
        h = texs[o]
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        tot = img.shape[0] * img.shape[1]
        if img.shape[2] == 4:
            opq = int((img[:, :, 3] >= OPAQUE_ALPHA).sum())
            a4 = img[:, :, 3]
        else:
            opq = tot
            a4 = np.full(img.shape[:2], 255, np.uint8)
        # Dab xblatex.c: alpha = not every texel >= 0xF0; soft = < SOFT_PERCENT %
        # of them opaque; edge alpha = the first/last row's mean (xblatex.c:592)
        info[o] = (int(opq < tot), int(opq * 100 < tot * SOFT_PERCENT), 1,
                   int(a4[0].mean()), int(a4[-1].mean()))
    return maxord + 1, info


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    bin_, scale = sys.argv[1], float(sys.argv[2])
    root = os.path.abspath(os.path.join(here, '..', '..'))
    tmp = tempfile.mkdtemp(prefix='xbmx')
    exe = sys.argv[3] if len(sys.argv) > 3 else os.path.join(tmp, 'xbmatcheck.exe')
    if len(sys.argv) <= 3:
        subprocess.check_call(['gcc', '-O1', '-I' + os.path.join(root, 'port', 'include'), '-o', exe,
                               os.path.join(here, 'xbmatcheck.c'), os.path.join(root, 'port', 'src', 'xblamat.c'),
                               os.path.join(root, 'port', 'src', 'xblamesh.c'),
                               os.path.join(root, 'port', 'src', 'xblacaff.c'), '-lz', '-lm'])

    # one rendergraph walk both sides share
    water, blends, draws, atests = [], [], [], []
    P, UV, COL, ORD, _ = mesh.xbla_mesh(bin_, draws=draws, uvscale=scale, water=water,
                                         blends=blends, model=False, atests=atests)
    n = len(P)
    blends = np.concatenate(blends) if blends else np.zeros(n, np.uint8)

    picn, picinfo = pics(bin_, ORD)
    alpha_of = {o: v[0] == 1 for o, v in picinfo.items()}
    alpha_t = np.array([alpha_of.get(int(o), False) for o in ORD], np.uint8)  # per-tri picture alpha

    # the C oracle
    with open(os.path.join(tmp, 'pics.txt'), 'w') as f:
        f.write('%d\n' % picn)
        for o, (a, s, e, ef, el) in sorted(picinfo.items()):
            f.write('%d %d %d %d %d %d\n' % (o, a, s, e, ef, el))
    out = subprocess.check_output([exe, bin_, repr(scale), os.path.join(tmp, 'pics.txt'), tmp]).decode()
    counts = out.splitlines()[0]
    rd = lambda nm: np.fromfile(os.path.join(tmp, nm), {'u8': np.uint8, 'i16': np.int16, 'i32': np.int32}[nm.rsplit('.', 1)[1]])
    dec_c, bak_c, fgt_c = rd('decal.u8').astype(bool), rd('backed.u8').astype(bool), rd('fights.u8').astype(bool)
    fad_c = rd('fades.u8').astype(bool)
    order_c = rd('sortlist.i32').astype(np.int64)

    # the Python side: the oracle's own copy of mark_decals (float64); the
    # Dab variant adds the back-to-back rule mark_decals omits (culled from
    # the C's own backed | fights)
    dec_py = mark_decals(P, COL, ORD, alpha_of).astype(bool)
    dec_dab = mark_decals_dab(P, COL, ORD, alpha_of, bak_c | fgt_c)
    ddiff = np.nonzero(dec_c != dec_py)[0]
    udiff = np.nonzero(dec_c != dec_dab)[0]
    ex = ['tri %d C=%d py=%d' % (int(i), int(dec_c[i]), int(dec_py[i])) for i in ddiff[:3]]

    # the opaque leaf's order: Dab's compareTex (gebeanstage.c:1250)
    # re-implemented over the C's own flags (cutoutsLast = 1; the total
    # order's index tie-break)
    def cmp_tex(i, j):
        a_has, b_has = int(alpha_t[i]), int(alpha_t[j])
        if a_has != b_has:
            return a_has - b_has
        ca, cb = int(bak_c[i] | fgt_c[i]), int(bak_c[j] | fgt_c[j])
        if ca != cb:
            return cb - ca if a_has else ca - cb
        if int(dec_c[i]) != int(dec_c[j]):
            return int(dec_c[i]) - int(dec_c[j])
        if int(ORD[i]) != int(ORD[j]):
            return int(ORD[i]) - int(ORD[j])
        return int(i) - int(j)  # nofog is 0 for all of them; the index tie-break

    order_py = np.array(sorted(range(n), key=functools.cmp_to_key(cmp_tex)), np.int64)
    omatch = np.array_equal(order_c, order_py)

    # triFades (gebeanstage.c:1240): (picture alpha or the walker's blend)
    # and a vertex alpha < FADE_ALPHA
    fad_py = ((alpha_t | blends.astype(bool)) & (COL[:, :, 3] < OPAQUE_ALPHA).any(axis=1)).astype(bool)
    fmatch = int(fad_c.sum()) == int(fad_py.sum())

    bad = []
    if len(udiff):
        bad.append('decal vs Dab rule %d: %s' % (len(udiff),
                 '; '.join('tri %d C=%d' % (int(i), int(dec_c[i])) for i in udiff[:3])))
    if not omatch:
        bad.append('sort order')
    if not fmatch:
        bad.append('fades %d vs %d' % (int(fad_c.sum()), int(fad_py.sum())))
    print(counts)
    print('decal vs mark_decals: %d of %d differ%s (the back-to-back rule, gebeanstage.c:2102)' %
          (len(ddiff), n, ': ' + '; '.join(ex) if len(ddiff) else ''))
    print('decal vs Dab rule (back-to-back included): %d of %d differ -> %s' %
          (len(udiff), n, 'OK' if not bad else '; '.join(bad)))
    sys.exit(1 if bad else 0)


main()
