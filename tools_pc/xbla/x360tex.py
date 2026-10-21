"""Xbox 360 (Xenos) texture decode for GoldenEye XBLA ('Bean') CAFF textures.

Format notes from perfect-dark-dabs-mod CLAUDE-notes/xbla.md (MIT): tiled
32x32-element tiles, pitch aligned to 32 texels (linear) / 128 texels (block);
a surface with a side <= 16 texels and >1 mip level keeps level 0 16 texels
into its tile (the packed mip tail); 8-in-16 byte swap flag.
"""
import struct
import numpy as np

FMT_8888, FMT_DXT1, FMT_DXT3, FMT_DXT5 = 6, 0x12, 0x13, 0x14


def _toff(x, y, w, lb):
    """Xenos 2D tiled element offset (bytes) for element (x, y); lb = log2(bytes/element)."""
    aw = (w + 31) & ~31
    macro = ((y >> 5) * (aw >> 5) + (x >> 5)) << (lb + 7)
    micro = ((x & 7) + ((y & 6) << 2)) << lb
    off = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 8) << (3 + lb)) + ((y & 1) << 4)
    return ((off & ~0x1FF) << 3) + ((y & 16) << 7) + ((off & 0x1C0) << 2) + \
        (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (off & 0x3F)


def untile(raw, wb, hb, bpb, dx=0, dy=0):
    lb = {4: 2, 8: 3, 16: 4}[bpb]
    ys, xs = np.mgrid[0:hb, 0:wb]
    o = _toff(xs + dx, ys + dy, wb + dx, lb)
    a = np.frombuffer(raw, np.uint8)
    need = int(o.max()) + bpb
    if need > len(a):
        a = np.concatenate([a, np.zeros(need - len(a), np.uint8)])
    return a[o[..., None] + np.arange(bpb)]


def packed_tail_shift(w, h, mips, block):
    """(dx, dy) in elements for level 0 inside a packed-mip-tail tile, else (0, 0)."""
    if mips <= 1 or min(w, h) > 16:
        return 0, 0
    step = 4 if block else 16
    return (0, step) if w > h else (step, 0)


def _c565(c):
    return np.stack([(c >> 11 & 31) * 255 // 31, (c >> 5 & 63) * 255 // 63, (c & 31) * 255 // 31], -1)


def _dxt_color(b, force4):
    u = lambda i: b[..., i].astype(np.uint32)
    c0, c1 = u(0) | u(1) << 8, u(2) | u(3) << 8
    bits = u(4) | u(5) << 8 | u(6) << 16 | u(7) << 24
    p0, p1 = _c565(c0), _c565(c1)
    four = (c0 > c1) | force4
    p2 = np.where(four[..., None], (2 * p0 + p1) // 3, (p0 + p1) // 2)
    p3 = np.where(four[..., None], (p0 + 2 * p1) // 3, 0)
    pal = np.stack([p0, p1, p2, p3], -2)
    sel = (bits[..., None] >> (2 * np.arange(16))) & 3
    rgb = np.take_along_axis(pal, sel[..., None].repeat(3, -1), 2)
    a = np.where((~four)[..., None] & (sel == 3), 0, 255) if force4 is False else np.full(sel.shape, 255)
    return rgb, a


def _dxt5_alpha(al):
    a0, a1 = al[..., 0].astype(np.int32), al[..., 1].astype(np.int32)
    bits = np.zeros(a0.shape, np.uint64)
    for i in range(6):
        bits |= al[..., 2 + i].astype(np.uint64) << np.uint64(8 * i)
    sel = ((bits[..., None] >> (np.arange(16, dtype=np.uint64) * np.uint64(3))) & np.uint64(7)).astype(np.int64)
    tab = np.zeros(a0.shape + (8,), np.int32)
    tab[..., 0], tab[..., 1] = a0, a1
    gt = a0 > a1
    for i in range(1, 7):
        tab[..., i + 1] = np.where(gt, ((7 - i) * a0 + i * a1) // 7,
                                   ((6 - i) * a0 + i * a1) // 5 if i <= 4 else 0)
    tab[..., 7] = np.where(gt, tab[..., 7], 255)
    return np.take_along_axis(tab, sel, -1)


def _blocks2img(rgb, a):
    hb, wb = rgb.shape[:2]
    im = np.concatenate([rgb, a[..., None]], -1).reshape(hb, wb, 4, 4, 4)
    return im.transpose(0, 2, 1, 3, 4).reshape(hb * 4, wb * 4, 4).astype(np.uint8)


def decode(raw, fmt, w, h, swap, mips=1):
    """Return RGBA uint8 (h, w, 4), top row first as stored (XBLA is v-flipped vs N64)."""
    if swap:
        r = bytearray(raw)
        r[0::2], r[1::2] = raw[1::2], raw[0::2]
        raw = bytes(r)
    if fmt == FMT_8888:
        dx, dy = packed_tail_shift(w, h, mips, False)
        t = untile(raw, w, h, 4, dx, dy)
        # byte order mapping verified on files\texture (ammo icon) by the spike
        return np.concatenate([t[..., 1:4], t[..., 0:1]], -1) if not swap else t[..., [2, 1, 0, 3]]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    dx, dy = packed_tail_shift(w, h, mips, True)
    if fmt == FMT_DXT1:
        rgb, a = _dxt_color(untile(raw, wb, hb, 8, dx, dy), False)
        return _blocks2img(rgb, a)[:h, :w]
    if fmt in (FMT_DXT3, FMT_DXT5):
        t = untile(raw, wb, hb, 16, dx, dy)
        rgb, _ = _dxt_color(t[..., 8:], True)
        al = t[..., :8]
        if fmt == FMT_DXT3:
            n = np.stack([(al[..., k // 2] >> (4 * (k % 2))) & 15 for k in range(16)], -1) * 17
        else:
            n = _dxt5_alpha(al)
        return _blocks2img(rgb, n.astype(np.uint8))[:h, :w]
    raise NotImplementedError(hex(fmt))


def read_textures(c):
    """Yield dict per texture header in an opened Caff: name,fmt,swap,w,h,mips,gpu(bytes|None)."""
    nf = len(c.files)
    pool = [k for k, f in enumerate(c.files)
            if c.sects[f[3] - 1][0] == '.gpu']
    for i, (a, st, sz, se) in enumerate(c.files):
        if sz != 112:
            continue
        h = c.blob(i)
        if not h.startswith(b'texture\0'):
            continue
        w, hh = struct.unpack('>HH', h[0x24:0x28])
        fmt, mips = h[0x1b] & 0x3f, h[0x30]
        gpu = None
        for j in range(i + 1, min(i + 3, nf)):
            if c.files[j][0] == a and c.sects[c.files[j][3] - 1][0] == '.gpu':
                gpu = c.blob(j)
                break
        if gpu is None and pool:
            # no own .gpu entry: texels live in the file's last .gpu entry (the
            # nameless "assetN" pool); header u32@0x28 = start, u32@0x2c = end
            off, end = struct.unpack('>II', h[0x28:0x30])
            pg = c.blob(pool[-1])
            if end > off and end <= len(pg):
                gpu = pg[off:end]
        nm = (c.names[a] if a < len(c.names) else 'asset%d' % a).replace('\\', '/').split('/')[-1]
        # D934: Dab's caffAssetName - asset ids are 1-based (entry a - 1); `name`
        # (entry a, the next asset's) stays for the texture-map name guard
        an = c.names[a - 1].replace('\\', '/').split('/')[-1] if 0 < a <= len(c.names) else ''
        yield dict(index=i, name=nm, aname=an, fmt=fmt, swap=h[0x1a] & 1, w=w, h=hh, mips=mips, gpu=gpu)
