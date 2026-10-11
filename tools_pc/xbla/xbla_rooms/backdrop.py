"""XBLA backdrop classification (port of Dab's takeBackdrop(), gebeanstage.c).

4J ring some levels with a panorama on a band of triangles far outside the
level.  A picture (ordinal) is the backdrop when no vertex of any of its
triangles lies over the level's rooms in plan (X/Z), or when at least half its
triangles are outside and it reaches out past the level by more than a third of
the level's size."""
import numpy as np


def classify(P, ORD, mn, mx):
    """P: (n,3,3) world tris; ORD: ordinal per tri; mn/mx: (x, z) bounds of every
    room.  Returns (bool mask of backdrop tris, {ordinal: (total, outside, past)})."""
    mn = np.asarray(mn, float); mx = np.asarray(mx, float)
    inside = ((P[:, :, 0] >= mn[0]) & (P[:, :, 0] <= mx[0]) &
              (P[:, :, 2] >= mn[1]) & (P[:, :, 2] <= mx[1]))
    over = inside.any(1)
    size = max(mx[0] - mn[0], mx[1] - mn[1])
    mask = np.zeros(len(P), bool); info = {}
    for o in np.unique(ORD[ORD >= 0]):
        sel = ORD == o
        tot = int(sel.sum()); out = int((~over[sel]).sum())
        x = P[sel][:, :, 0]; z = P[sel][:, :, 2]
        past = max(mn[0] - x.min(), mn[1] - z.min(), x.max() - mx[0], z.max() - mx[1])
        if tot and (out == tot or (out * 2 >= tot and past > size / 3.0)):
            mask |= sel; info[int(o)] = (tot, out, float(past))
    return mask, info
