"""Texture-side fixes ported from Dab's Perfect Dark mod (port/src/gebean.c).

bleed_cutout  <- beanBleedCutout() (gebean.c:4068, called :4299)
key_stencil   <- beanKeyStencil()  (gebean.c:4553, applied :4754 when
                 beanTexBlendedOnly() :4510 holds; STENCIL_DARK = 48)
Both take/return an (h, w, 4) uint8 RGBA array.  Constants and thresholds are his.
"""
import collections
import numpy as np

STENCIL_DARK = 48


def bleed_cutout(rgba):
    """Clear (alpha 0) texels take the colour of the nearest solid one, a ring
    at a time, the picture repeating.  Only pictures whose alpha is all 0/255
    with some of each.  Returns True if changed."""
    h, w = rgba.shape[:2]
    a = rgba[:, :, 3]
    if bool(((a != 0) & (a != 255)).any()):
        return False
    solid = (a != 0)
    if solid.all() or not solid.any():
        return False
    filled = solid.ravel().copy()
    flat = rgba.reshape(-1, 4)
    q = collections.deque(np.nonzero(filled)[0].tolist())
    while q:
        i = q.popleft()
        x, y = i % w, i // w
        for j in (y * w + (x + 1) % w, y * w + (x + w - 1) % w,
                  ((y + 1) % h) * w + x, ((y + h - 1) % h) * w + x):
            if not filled[j]:
                filled[j] = True
                flat[j, :3] = flat[i, :3]
                q.append(j)
    return True


def key_stencil(rgba):
    """Lettering/signs drawn on black in a picture with no alpha: the black
    made clear, ramped by brightness.  Returns True if anything was keyed."""
    h, w = rgba.shape[:2]
    n = w * h
    if w < 8 or h < 8:
        return False
    p = rgba[:, :, :3].astype(np.int32)
    if (rgba[:, :, 3] < 0xf0).any():
        return False
    lum = p.sum(2) // 3
    sat = p.max(2) - p.min(2)
    isdark = lum < STENCIL_DARK
    ismid = (~isdark) & (lum < 120)
    isbright = lum >= 120
    dark, mid, bright = int(isdark.sum()), int(ismid.sum()), int(isbright.sum())
    satsum = int(sat[isbright].sum())
    em = np.zeros((h, w), bool)
    em[0, :] = em[-1, :] = em[:, 0] = em[:, -1] = True
    edge, edgedark = int(em.sum()), int((em & isdark).sum())
    if dark * 4 < n or dark * 100 > n * 95 or bright * 20 < n:
        return False
    # stripes / checks: count of distinct dark-pattern rows and columns (his loop
    # only tests <= 4, so a set size is equivalent)
    m = isdark.astype(np.uint8)
    rows = len({m[y].tobytes() for y in range(h)})
    cols = len({m[:, x].tobytes() for x in range(w)})
    if rows <= 4 or cols <= 4:
        return False
    avgsat = satsum // bright
    grey = avgsat < 24 and mid * 10 < n and edgedark * 10 >= edge * 3
    sign = (not grey) and avgsat >= 40 and edgedark * 10 >= edge * 9
    if not grey and not sign:
        return False
    if grey:
        clear = isdark
    else:
        clear = np.zeros((h, w), bool)
        stack = [(y, x) for y in range(h) for x in range(w) if em[y, x] and isdark[y, x]]
        for y, x in stack:
            clear[y, x] = True
        while stack:
            y, x = stack.pop()
            for yy, xx in ((y, x - 1), (y, x + 1), (y - 1, x), (y + 1, x)):
                if 0 <= yy < h and 0 <= xx < w and not clear[yy, xx] and isdark[yy, xx]:
                    clear[yy, xx] = True
                    stack.append((yy, xx))
    rgba[:, :, 3] = np.where(clear, (lum * 255 // STENCIL_DARK).astype(np.uint8), rgba[:, :, 3])
    return True
