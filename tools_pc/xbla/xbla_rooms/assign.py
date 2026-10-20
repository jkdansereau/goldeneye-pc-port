"""Room assignment pass: assign every XBLA triangle to an N64 room."""
import collections
import numpy as np
import xbla_spatial as xs


def assign(P, rooms, grid, X64, R64):
    """Return room index per triangle (0 = unassigned) and method
    (1 nearest agreeing N64 tri, 2 AABB containment, 3 nearest room box, 0 none)."""
    N, A = xs.tri_normals(P)
    S = xs.samples(P).reshape(len(P), -1, 3)
    cen = P.mean(1)
    room = np.zeros(len(P), int); how = np.zeros(len(P), int)
    # method 1: majority room of nearest agreeing N64 triangle over 4 samples
    nsamp = S.shape[1]
    r, _ = grid.nearest(S.reshape(-1, 3), np.repeat(N, nsamp, 0), 3.0, 0.7)
    r = r.reshape(len(P), nsamp)
    for k in range(len(P)):
        h = r[k][r[k] >= 0]
        if len(h):
            room[k] = collections.Counter(R64[h].tolist()).most_common(1)[0][0]; how[k] = 1
    # method 2: majority room of the nearest N64 surface points (any facing, any
    # distance). Room AABBs overlap heavily, so containment picks wrong rooms.
    if (how == 0).any():
        from scipy.spatial import cKDTree
        T64 = grid.T
        pts = np.concatenate([T64.mean(1), T64[:, 0], T64[:, 1], T64[:, 2],
                              (T64[:, 0] + T64[:, 1]) / 2, (T64[:, 1] + T64[:, 2]) / 2, (T64[:, 2] + T64[:, 0]) / 2])
        prm = np.tile(R64, 7)
        tree = cKDTree(pts)
        k = np.nonzero(how == 0)[0]
        _, nn = tree.query(S[k].reshape(-1, 3))
        nn = prm[nn].reshape(len(k), nsamp)
        for j in range(len(k)):
            room[k[j]] = collections.Counter(nn[j].tolist()).most_common(1)[0][0]; how[k[j]] = 2
    # (fallbacks below no longer reached; kept for --legacy comparison)
    boxes = []
    for i, ro in rooms.items():
        if len(ro['T']):
            lo, hi = ro['T'].reshape(-1, 3).min(0), ro['T'].reshape(-1, 3).max(0)
            boxes.append((float(np.prod(np.maximum(hi - lo, 1))), i, lo, hi))
    boxes.sort()
    for k in np.nonzero(how == 0)[0]:
        for _, i, lo, hi in boxes:
            if (cen[k] >= lo).all() and (cen[k] <= hi).all():
                room[k] = i; how[k] = 2; break
    # method 3: nearest room box (distance 0 when inside) for the rest -- the
    # remodelled XBLA terrain that sits outside every N64 room box.
    k = np.nonzero(how == 0)[0]
    if len(k):
        # distance from centroid to each box (0 when inside)
        C = cen[k]
        d = np.stack([
            np.maximum(np.maximum(lo - C, 0.0), C - hi) for _, i, lo, hi in boxes
        ], 1) if boxes else np.zeros((len(k), 0))
        if d.size:
            m = np.argmin(np.sum(d * d, 1), 1)
            for j in range(len(k)):
                room[k[j]] = boxes[m[j]][1]; how[k[j]] = 3
    return room, how
