"""Decal detection (port of Dab's gebeanstage.c markDecals / decalCovered /
decalOnOther / triOther).  A triangle lying flat (within DECAL_DIST) on a
triangle of another picture is a decal on it (Rare's lettering, hazard stripes,
badges are coplanar with the surface under them): it is drawn in the decal
render mode (ZMODE_DEC + Z_UPD) and lifted DECAL_LIFT along its normal.
Not ported: markBacked/markFights (back-to-back sheets), so pairs facing
opposite ways are skipped instead of being tested with triCulled()."""
import collections
import numpy as np

DECAL_DIST = 1.0
DECAL_COS = 0.999
DECAL_LIFT = 2.0
SHADE_APART = 48.0
CELL = 64.0
MAX_CELLS = 4096


def _closest_d2(p, a, b, c):
    """Squared distance from p to triangle abc (Ericson), numpy 3-vectors."""
    ab, ac, ap = b - a, c - a, p - a
    d1, d2 = ab @ ap, ac @ ap
    if d1 <= 0 and d2 <= 0:
        q = a
    else:
        bp = p - b; d3, d4 = ab @ bp, ac @ bp
        if d3 >= 0 and d4 <= d3:
            q = b
        else:
            vc = d1 * d4 - d3 * d2
            if vc <= 0 and d1 >= 0 and d3 <= 0:
                q = a + ab * (d1 / (d1 - d3))
            else:
                cp = p - c; d5, d6 = ab @ cp, ac @ cp
                if d6 >= 0 and d5 <= d6:
                    q = c
                else:
                    vb = d5 * d2 - d1 * d6
                    if vb <= 0 and d2 >= 0 and d6 <= 0:
                        q = a + ac * (d2 / (d2 - d6))
                    else:
                        va = d3 * d6 - d5 * d4
                        if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
                            q = b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)))
                        else:
                            den = 1.0 / (va + vb + vc)
                            q = a + ab * (vb * den) + ac * (vc * den)
    d = p - q
    return float(d @ d)


def mark_decals(P, COL, ORD, alpha_of):
    """P[N,3,3], COL[N,3,4], ORD[N], alpha_of: {ordinal: bool}.  -> bool[N]."""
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
    # grid: every triangle in the cells of its bounding box (Dab's tgridAdd)
    lo = np.floor(P.min(1) / CELL).astype(np.int64); hi = np.floor(P.max(1) / CELL).astype(np.int64)
    grid = collections.defaultdict(list)
    for i in range(n):
        if not valid[i]: continue
        if int((hi[i] - lo[i] + 1).prod()) > MAX_CELLS: continue
        for x in range(lo[i, 0], hi[i, 0] + 1):
            for y in range(lo[i, 1], hi[i, 1] + 1):
                for z in range(lo[i, 2], hi[i, 2] + 1):
                    grid[(x, y, z)].append(i)
    grid = {k: np.array(v) for k, v in grid.items()}

    def flat_others(i, q):
        """o: other picture, same facing, coplanar with i, q on/near it."""
        c = grid.get(tuple(np.floor(q / CELL).astype(np.int64)))
        if c is None: return []
        c = c[c != i]
        c = c[(ordv[c] != ordv[i]) | (np.abs(shade[c] - shade[i]) > SHADE_APART)]
        if not len(c): return []
        c = c[N[c] @ N[i] >= DECAL_COS]       # opposite-facing pairs skipped (module doc)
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


def lift_vec(P):
    """DECAL_LIFT along each triangle's normal -> [N,3] (zero for degenerate)."""
    nn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    ln = np.linalg.norm(nn, axis=1)
    out = np.zeros_like(nn)
    ok = ln > 0
    out[ok] = nn[ok] / ln[ok, None] * DECAL_LIFT
    return out
