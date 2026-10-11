"""N64 filter pass: keep the N64 triangles of one room DL that XBLA has no
surface for (hybrid rooms)."""
import collections, struct
import numpy as np

_COVER_W = np.array([[1/3, 1/3, 1/3], [.8, .1, .1], [.1, .8, .1], [.1, .1, .8],
                     [.45, .45, .1], [.1, .45, .45], [.45, .1, .45]])


def n64_filter(g, vtx, pos, grid, thr, keep_below, dbg=None):
    """Keep the N64 triangles of one room DL that XBLA has no surface for.

    XBLA's Dam background lacks some N64 geometry outright (the backdrop
    mountain cards, texnums 948/949, and the reservoir water 1511, which XBLA
    draws from a separate stride-36 buffer), so replacing a whole room left
    holes.  A triangle is kept when fewer than `keep_below` of its sample
    points lie within `thr` of any XBLA triangle.  Returns the DL words up to
    (not including) G_ENDDL with dropped tri4 slots zeroed and fully dropped
    tri4 commands removed, or None when nothing is kept; plus (kept, total)."""
    words = [g[k:k + 8] for k in range(0, len(g) - 7, 8)]
    buf = [None] * 64; tris = []; texs = []; tex = -1  # (word index, slot, world tri)
    for k, w in enumerate(words):
        w0, w1 = struct.unpack('>II', w); op = w0 >> 24
        if op == 0xB8: words = words[:k]; break
        if op == 0xC0: tex = w1
        if op == 0x04:
            par = (w0 >> 16) & 0xFF; n = (par >> 4) + 1; v0 = par & 15; o = w1 & 0xFFFFFF
            for j in range(n):
                x, y, z = struct.unpack_from('>hhh', vtx, o + 16 * j)
                buf[v0 + j] = (x + pos[0], y + pos[1], z + pos[2])
        elif op == 0xB1:
            for s in range(4):
                a, b, c = (w1 >> 8 * s) & 15, (w1 >> (8 * s + 4)) & 15, (w0 >> 4 * s) & 15
                if a == b == c == 0 or not (buf[a] and buf[b] and buf[c]): continue
                tris.append((k, s, (buf[a], buf[b], buf[c]))); texs.append(tex)
    if not tris:
        return None, (0, 0)
    T = np.array([t[2] for t in tris], float)
    S = (T[:, None, :, :] * _COVER_W[None, :, :, None]).sum(2).reshape(-1, 3)
    r, _ = grid.nearest(S, np.zeros_like(S), thr, 0.0)
    cov = (r >= 0).reshape(len(T), len(_COVER_W)).mean(1)
    drop = collections.defaultdict(set)
    for (k, s, _), cv in zip(tris, cov):
        if cv >= keep_below: drop[k].add(s)
    kept = int((cov < keep_below).sum())
    if dbg is not None:
        dbg.extend((texs[i], T[i]) for i in np.nonzero(cov < keep_below)[0])
    if not kept:
        return None, (0, len(tris))
    out = bytearray()
    for k, w in enumerate(words):
        if k in drop:
            w0, w1 = struct.unpack('>II', w)
            for s in drop[k]:
                w0 &= ~(15 << 4 * s); w1 &= ~(0xFF << 8 * s)
            if (w0 & 0xFFFF) == 0 and w1 == 0: continue
            w = struct.pack('>II', w0, w1)
        out += w
    return bytes(out), (kept, len(tris))
