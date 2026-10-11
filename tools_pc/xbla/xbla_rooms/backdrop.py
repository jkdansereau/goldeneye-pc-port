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


# ---- sidecar blob (read by port/src/xblabackdrop.c) -------------------------
# Dab draws the backdrop after the sky, camera-relative, with no depth test or
# write, far triangles first (gebeanStageRenderBackdrop()).  Dealt into the
# rooms it was depth-tested against the level and ordered with it, so mountains
# overlapped it and its folds showed back-to-front.  Here it is its own blob:
#   'XBD1' u32 ntri  u32 texword0  u32 texnum  u32 nwords  nwords*(u32,u32)
#   then per vertex (3 per tri): f32 x,y,z (level units)  s16 s,t  u8 r,g,b,a
import struct


def prologue(cc_w0, cc_w1):
    """Raw GBI state words (as emit_room's blended pass, minus the z test)."""
    return [(0xE7000000, 0), (0xBA001402, 0x00100000),
            (0xB900031D, 0x00504948),            # G_RM_AA_XLU_SURF: BLEND_RM without Z_CMP
            (cc_w0, cc_w1), (0xBA001001, 0),     # TEXTLOD -> G_TL_TILE
            (0xBB003001, 0xFFFFFFFF), (0xBA001102, 0), (0xBA000C02, 0x00002000)]


def blend_cc(cc_w0, cc_w1):
    """emit_room.set_state's 'blend' combiner: alpha = TEXEL0 * SHADE alpha."""
    return (cc_w0 & ~((7 << 12) | (7 << 9)) | (1 << 12) | (4 << 9),
            cc_w1 & ~((7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 7)
            | (7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 0)


def build_blob(P, UV, COL, W, H, slot, flipv, center):
    """P (n,3,3) level units, UV (n,3,2), COL (n,3,4) -> bytes, tris far-first."""
    order = np.argsort(-np.linalg.norm(P.mean(1) - np.asarray(center, float), axis=1), kind='stable')
    cw0, cw1 = blend_cc(0xFC26A004, 0x1FFC93FC)
    words = prologue(cw0, cw1)
    out = bytearray(b'XBD1' + struct.pack('<IIII', len(P), 0xC0080003, slot, len(words)))
    for w0, w1 in words: out += struct.pack('<II', w0, w1)
    for k in order:
        u0 = np.floor(UV[k][:, 0].min()); vm = np.floor(UV[k][:, 1].max())
        for q in range(3):
            u = UV[k][q, 0] - u0
            v = -(UV[k][q, 1] - vm) if flipv else UV[k][q, 1] - np.floor(UV[k][:, 1].min())
            s = int(round(u * W * 32)); t = int(round(v * H * 32))
            assert -32768 <= s <= 32767 and -32768 <= t <= 32767, (s, t)
            c = COL[k][q]
            out += struct.pack('<fffhhBBBB', *[float(x) for x in P[k][q]], s, t, int(c[0]), int(c[1]), int(c[2]), int(c[3]))
    return bytes(out)
