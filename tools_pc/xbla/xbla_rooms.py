#!/usr/bin/env python3
"""XBLA ("Bean") level geometry -> N64 PC bg sidecar rooms (offline data route).

  census  : collect every texnum referenced by the bg display lists of all
            levels in a pccg sidecar set (plus optional model texnums from a
            GE_TEXNUMDUMP log) and emit the free texture-table slots.
  analyze : assign every XBLA `new\\` triangle to an N64 room, print per-room counts.
  emit    : rebuild the level's bg sidecar seg inside a copy of pccg.bin with
            chosen rooms' geometry replaced by XBLA triangles (vertices, UVs
            rescaled to each XBLA texture's own size, DLs) and write the XBLA
            textures into the pack's per-level override dir
            (<pack>/textures/<stage>/).  The game's unmodified loader draws
            the result.

Slot design (unique texture slots): every XBLA texture ordinal gets its own
texnum from the free table range, so converted rooms reference texnums no
other level or model uses.  The pack serves those texnums only for this
level (per-level override dir), and a pack miss falls back to the (small)
vanilla table texture.  No game-code or port-layer change is needed.

All paths are arguments; nothing from the XBLA dump or the ROM is written
into the repo.  Needs numpy + PIL.  See docs/dev/XBLA-ROOMS.md.
"""
import argparse, csv, os, re, struct, sys, zlib, collections
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from caff import Caff
import x360tex
import xbla_spatial as xs


# ------------------------------------------------------------------ sidecar seg
def read_manifest(path):
    return {r['name']: (int(r['offset']), int(r['size'])) for r in csv.DictReader(open(path))}


def inflate(d, o):
    return zlib.decompressobj(-15).decompress(d[o + 2:])


def deflate(raw):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return b'\x11\x72' + c.compress(raw) + c.flush()


class Seg:
    """The PC-layout bg seg: LE header/room table in the prefix, then point blobs, then DL blobs."""
    def __init__(s, d):
        s.d = d
        s.table = struct.unpack_from('<I', d, 4)[0] & 0xFFFFFF
        s.rooms = []
        off, i = s.table, 0
        while True:
            p, pr, se = struct.unpack_from('<III', d, off)
            pos = struct.unpack_from('<fff', d, off + 12)
            if i > 0 and p == pr == se == 0:
                break
            s.rooms.append([p & 0xFFFFFF, pr & 0xFFFFFF, se & 0xFFFFFF, pos])
            i += 1; off += 24
        offs = sorted({x for r in s.rooms for x in r[:3] if x})
        s.size = {}
        for a, b in zip(offs, offs[1:] + [len(d)]):
            s.size[a] = b - a
        s.prefix_end = offs[0]

    def blob(s, off):
        return s.d[off:off + s.size[off]]


def room_n64(seg):
    """Per room: world triangles, texnum list, vertex colours (RGBA)."""
    out = {}
    for i, (p, pr, se, pos) in enumerate(seg.rooms):
        if i == 0 or not p or i == len(seg.rooms) - 1:
            continue
        vtx = inflate(seg.d, p)
        T, X, R = [], [], []
        for off in (pr, se):
            if off:
                g = inflate(seg.d, off)
                xs.walk(g, vtx, i, T, X, R, pos)
        C = np.frombuffer(vtx, np.uint8).reshape(-1, 16)[:, 12:16]
        out[i] = dict(T=np.array(T, float).reshape(-1, 3, 3), X=np.array(X, int), C=C)
    return out


# ------------------------------------------------------------------ XBLA level UV scale
# A level's UVs are s16 in 1/N of a repeat, N per level.  The only place N is
# written is the level's shaders (.gpu): a big-endian float literal 1/128 or
# 1/256; levels with neither are 1/1024 (Dab's ge-bean.md, "HD Dam had no
# ground ... and every level's UV scale", 2026-09-21).  His per-level table is
# the fallback and the cross-check.
UV_TABLE = dict({k: 128 for k in ('dam', 'train')},
                **{k: 256 for k in ('archives', 'bunker', 'bunker2', 'cavern', 'control', 'cradle', 'depot',
                                    'facility', 'frigate', 'runway', 'statuepark', 'streets', 'surface')})
_UV_LIT = {128: b'\x3c\x00\x00\x00', 256: b'\x3b\x80\x00\x00'}


def level_uv_scale(c, level):
    """-> (N, source, {N: aligned literal count}).  source: 'shader' (one
    literal kind present), 'shader-none' (neither: 1/1024), 'table' (both
    present), with ' MISMATCH(table N)' when the result and the table differ."""
    gpu = xs._pool(c, '.gpu')
    hits = {}
    for n, lit in _UV_LIT.items():
        k = gpu.find(lit); cnt = 0
        while k >= 0:
            cnt += (k % 4 == 0); k = gpu.find(lit, k + 1)
        hits[n] = cnt
    present = [n for n, v in hits.items() if v]
    table = UV_TABLE.get(level, 1024)
    if len(present) == 1:
        n, src = present[0], 'shader'
    elif not present:
        n, src = 1024, 'shader-none'
    else:
        n, src = table, 'table'
    if n != table:
        src += ' MISMATCH(table %d)' % table
    return n, src, hits


# ------------------------------------------------------------------ XBLA triangles with UVs
def xbla_mesh(path, draws=None, uvscale=1024, water=None):
    """Rendergraph walk (same as xbla_spatial.xbla_triangles) but also returns UV + colour per vertex.
    Returns P[N,3,3] f64, UV[N,3,2] f64 (units of one texture repeat), COL[N,3,4] u8 (RGBA), ORD[N].
    With a `water` list, stride-36 draws are decoded too (Dab's ge-bean.md: a level's
    stride 36 is water -- packed word, position +4, normal +16, UV +20 at the level's
    scale, tangent +24, second pair +28, colour +32; the material's last picture is
    the colour) and a per-triangle bool mask is appended to `water` per draw."""
    c = Caff(path)
    data, gpu, st = xs._pool(c, '.data'), xs._pool(c, '.gpu'), xs._pool(c, '.stream')
    ntex = sum(1 for _ in x360tex.read_textures(c))
    ub = lambda b, o: struct.unpack('>I', b[o:o + 4])[0]
    ibs = {}
    for o in range(0, len(data) - 16, 4):
        obj, off, size, kind = struct.unpack('>IIII', data[o:o + 16])
        w = 4 if kind == 6 else 2
        if kind not in (1, 6) or size == 0 or size % w or off + size > len(gpu) or obj >= len(data):
            continue
        ibs.setdefault(obj, (off, size, w))
    end = min(ub(st, 4), len(st)); pc = 0x24; vb = 0; tex = -1; inst = -1
    outP, outU, outC, outO = [], [], [], []
    cache = {}

    def getvb(desc):
        if desc in cache: return cache[desc]
        r = None
        if desc + 16 <= len(data):
            stride, off, size = ub(data, desc), ub(data, desc + 8), ub(data, desc + 12)
            ok36 = stride == 36 and water is not None
            if (stride in (24, 32) or ok36) and off + size <= len(gpu):
                n = size // stride
                raw = np.frombuffer(gpu, np.uint8, count=n * stride, offset=off).reshape(n, stride)
                p0, u0 = (4, 20) if stride == 36 else (0, 16)
                pos = np.frombuffer(raw[:, p0:p0 + 12].tobytes(), '>f4').reshape(n, 3).astype(np.float64)
                uv = np.frombuffer(raw[:, u0:u0 + 4].tobytes(), '>i2').reshape(n, 2).astype(np.float64) / float(uvscale)
                # last 4 bytes: A B G R -- Dab's beanColour() (gebean.c): "Bean stores
                # the bytes alpha, blue, green, red" (read as ARGB, the sniper's wooden
                # stock came out blue).  We had read them A R G B: R/B swapped.
                col = raw[:, stride - 4:]
                rgba = np.stack([col[:, 3], col[:, 2], col[:, 1], col[:, 0]], 1)
                r = (pos, uv, rgba, stride == 36)
        cache[desc] = r
        return r

    steps = 0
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
            tex = vals[3] if cnt == 4 and vals[3] < ntex else (vals[0] if vals else -1)
        elif typ in (0x01, 0x30) and size >= 16 and inst < 0:
            prim, count, ib = ub(st, pc + 4), ub(st, pc + 8), ub(st, pc + 12)
            v = getvb(vb); row = ibs.get(ib)
            if v is not None and row and count >= 3 and count * row[2] <= row[1]:
                off, _, w = row
                idx = np.frombuffer(gpu, '>u4' if w == 4 else '>u2', count=count, offset=off).astype(np.int64)
                if prim == 4: tri = idx[:count // 3 * 3].reshape(-1, 3)
                elif prim == 13:
                    q = idx[:count // 4 * 4].reshape(-1, 4); tri = np.concatenate([q[:, [0, 1, 2]], q[:, [0, 2, 3]]])
                elif prim == 5: tri = np.stack([np.full(count - 2, idx[0]), idx[1:-1], idx[2:]], 1)
                else: tri = np.zeros((0, 3), np.int64)
                if len(tri):
                    tri = tri[(tri < len(v[0])).all(1)]
                    P = v[0][tri]
                    ok = np.isfinite(P).all((1, 2)) & (np.abs(P) < 1e8).all((1, 2))
                    outP.append(P[ok]); outU.append(v[1][tri][ok]); outC.append(v[2][tri][ok])
                    outO.append(np.full(int(ok.sum()), tex if 0 <= tex < ntex else -1))
                    if draws is not None: draws.append(np.full(int(ok.sum()), pc))
                    if water is not None: water.append(np.full(int(ok.sum()), v[3]))
        pc += size
    cat = lambda L, s: np.concatenate(L) if L else np.zeros(s)
    return cat(outP, (0, 3, 3)), cat(outU, (0, 3, 2)), cat(outC, (0, 3, 4)).astype(np.uint8), cat(outO, (0,)).astype(int), c


# ------------------------------------------------------------------ room assignment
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


def build_grid(rooms):
    T = np.concatenate([r['T'] for r in rooms.values()])
    X = np.concatenate([r['X'] for r in rooms.values()])
    R = np.concatenate([np.full(len(r['T']), i) for i, r in rooms.items()])
    k = X >= 0
    T, X, R = T[k], X[k], R[k]
    return xs.Grid(T), X, R, T


# ------------------------------------------------------------------ N64 texture dims
class DimCache:
    def __init__(s, rom, il):
        s.rom = open(rom, 'rb').read()
        s.rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(il) if l.strip()]
        s.c = {}

    def __call__(s, t):
        if t not in s.c:
            off, _ = s.rows[t]; b = s.rom[off:off + 64]
            if (b[0] >> 6) & 1:
                fmt = b[1]; ncol = b[2] + 1; pal = ncol * 2 if fmt >= 9 else 0
                s.c[t] = (b[3 + pal], b[4 + pal])
            else:
                v = (b[1] << 16) | (b[2] << 8) | b[3]
                s.c[t] = ((v >> 12) & 0xFF, (v >> 4) & 0xFF)
        return s.c[t]


# ------------------------------------------------------------------ census
_TEXHDR_PATCH = None

def _patch_texheader(rom, rows):
    """Point tools_pc/texheader.load at this run's rom/rows so texdecode works
    without a repo-root data/ dir (a stray one shadows the game's data dir)."""
    global _TEXHDR_PATCH
    if _TEXHDR_PATCH is not None:
        return
    sys.path.insert(0, os.path.normpath(os.path.join(
        os.path.dirname(os.path.abspath(__file__)), os.pardir)))
    import texheader
    texheader.load = lambda region='sidecar': (rom, rows)
    _TEXHDR_PATCH = (rom, rows)

def dl_texnums(raw):
    """Texnums of every 0xC0 (texture) command in a raw DL; a raw scan, so
    operand words that merely START with 0xC0 may false-positive -- conservative
    for slot selection (they only shrink the free set)."""
    out = set()
    for k in range(0, len(raw) // 8):
        w0 = struct.unpack_from('>I', raw, 8 * k)[0]
        if w0 >> 24 == 0xC0:
            out.add(struct.unpack_from('>I', raw, 8 * k + 4)[0])
    return out


def slot_dummy_ok(rom, row, row_table, t):
    """The pack replacement takes over the upload, but the dummy's N64 format
    still steers the Fix-1 transparency rules (port/fast3d/gfx_pc.cpp):
    I/IA dummies rebuild alpha from the pack image's luminance (dark art ->
    holes), and a CI dummy with a transparent palette entry used by its texels
    (or an RGBA dummy with any alpha < 255) forces a vanilla fallback.  A slot
    is safe only if its dummy decodes fully opaque.  Non-zlib dummies decode
    via tools_pc/texdecode (lookup codecs); zlib dummies via plain zlib for
    the trivial formats; anything else is rejected."""
    off, _ = row
    blob = rom[off:off + max(8, row[1])]
    if len(blob) < 4:
        return False
    if (blob[0] >> 6) & 1:                       # zlib header
        fmt = blob[1]; ncol = blob[2] + 1
        if 9 <= fmt <= 12:                        # CI24/CI16/CI8/CI4: 16-bit palettes
            p = 3 + ncol * 2
            pal = blob[3:p]
            return bool(pal) and all((pal[k] << 8 | pal[k + 1]) & 0x3C00
                                     for k in range(0, len(pal) - 1, 2))
        if fmt in (4, 5, 6, 7, 8):               # IA16/IA8/IA4/I8/I4: alpha = luminance
            return False
        try:
            px = zlib.decompress(blob[5:])
        except zlib.error:
            return False
        if fmt == 0:                              # RGBA32: byte 3 of every texel is A
            return all(px[k] == 255 for k in range(3, min(len(px), blob[3] * blob[4] * 4), 4))
        if fmt == 2 or fmt == 3:                 # RGB24/RGB15: no alpha channel
            return True
        return False
    try:                                          # non-zlib: lookup codecs via texdecode
        import texheader, texdecode
        _patch_texheader(rom, row_table)
        _, imgs = texdecode.decode(t, 'sidecar', max_lods=1)
    except Exception:
        return False
    if not imgs:
        return False
    im = imgs[0]
    if im.get('rows') is None:
        return False
    px = [p for r in im['rows'] for p in r]
    f = im['format']
    if 9 <= f <= 12:                              # CI: palette alpha nibble (0xABGR)
        return bool(px) and all((p >> 10) & 0xF for p in px)
    if f == 1:                                    # RGBA16: 5551
        return bool(px) and all(p & 1 for p in px)
    if f == 0:                                    # RGBA32
        return bool(px) and all((p >> 24) & 0xFF == 255 for p in px)
    if f in (2, 3):                               # RGB24/RGB15: no alpha
        return True
    return False


def slot_dims(rom, rows, t):
    """(w, h) of table texture t as the game uploads it -- the tile size the
    renderer divides s/t by (port/fast3d/gfx_pc.cpp: u / tex_width)."""
    off, _ = rows[t]
    b = rom[off:off + 1024]
    if (b[0] >> 6) & 1:                          # zlib header: dims follow the palette
        fmt = b[1]; ncol = b[2] + 1; pal = ncol * 2 if fmt >= 9 else 0
        return b[3 + pal], b[4 + pal]
    import texdecode
    _patch_texheader(rom, rows)
    _, imgs = texdecode.decode(t, 'sidecar', max_lods=1)
    return len(imgs[0]['rows'][0]), len(imgs[0]['rows'])


def cmd_census(a):
    man = read_manifest(os.path.join(a.pccg, 'manifest.csv'))
    big = open(os.path.join(a.pccg, 'pccg.bin'), 'rb').read()
    # Slots are served per-level (<pack>/textures/<stage>/), so texnums used by
    # OTHER levels are harmless (no flat file -> they keep the vanilla dummy).
    # Only the converted level's own references (its bg DLs + the models it
    # loads, from the per-level GE_TEXNUMDUMP log) must be excluded.
    per_level = {}
    for name in sorted(man):
        if not name.startswith('bg/'):
            continue
        off, size = man[name]
        seg = Seg(big[off:off + size])
        used = set()
        for p, pr, se in [(x[0], x[1], x[2]) for x in seg.rooms]:
            for o in (pr, se):
                if not o:
                    continue
                if seg.d[o:o + 2] != b'\x11\x72':
                    continue   # zeroed/foreign blob: no DL words
                try:
                    used |= dl_texnums(inflate(seg.d, o))
                except zlib.error as e:
                    print('  census: %s blob @%x skipped (%s)' % (name, o, e))
        per_level[name] = used
    level_refs = set(per_level.get(a.keep, set()))
    models = set()
    if a.texnumd:
        for line in open(a.texnumd, errors='ignore'):
            m = re.search(r'tn=(\d+)', line)
            if m:
                models.add(int(m.group(1)))
    level_refs |= models
    rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(a.imagelist) if l.strip()]
    table = len(rows)
    rom = open(a.rom, 'rb').read()
    free = []
    for t in range(table):
        off, _ = rows[t]
        if off <= 0 or t in level_refs or not slot_dummy_ok(rom, rows[t], rows, t):
            continue
        free.append(t)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(['slot'])
        for t in free:
            w.writerow([t])
    print('table entries', table, 'level refs (bg+models)', len(level_refs), 'free slots', len(free))


# ------------------------------------------------------------------ DL emit
def s16(x):
    return int(max(-32768, min(32767, round(x))))


def color_gain(n64c, xlac, lo=0.4, hi=1.8):
    """Per-channel gain bringing the XBLA albedo means to the N64 room's baked
    brightness (N64 vertex colours are baked light; XBLA's are flat albedo)."""
    g = []
    for ch in range(3):
        m = float(n64c[:, ch].mean()) if len(n64c) else 0.0
        x = float(xlac[:, ch].mean()) if len(xlac) else 0.0
        g.append(max(lo, min(hi, m / x)) if x > 16.0 else 1.0)
    return g


def split_fit(P, UV, COL, ORD, texinfo, lim=30000, depth=4):
    """Split triangles whose texture span cannot be stated in s10.5 texels
    (|s|,|t| <= 32767 after centring) into four, recursively; a tiled XBLA
    face on a 1024 texture only fits about two repeats per triangle."""
    def span_ok(uv, o):
        info = texinfo.get(int(o))
        if info is None: return True
        su = (uv[:, 0].max() - uv[:, 0].min() + 1) * info['w'] * 32
        sv = (uv[:, 1].max() - uv[:, 1].min() + 1) * info['h'] * 32
        return su <= 2 * lim and sv <= 2 * lim
    oP, oU, oC, oO = [], [], [], []
    stack = [(P[k], UV[k], COL[k].astype(float), ORD[k], 0) for k in range(len(P))]
    while stack:
        p, uv, c, o, d = stack.pop()
        if d == 0 and not span_ok(uv / 16.0, o):
            oP.append(p); oU.append(uv); oC.append(c); oO.append(o); continue   # hopeless span: leave for the drop path
        if d >= depth or span_ok(uv, o):
            oP.append(p); oU.append(uv); oC.append(c); oO.append(o); continue
        m = lambda a, i, j: (a[i] + a[j]) / 2
        mp = [m(p, 0, 1), m(p, 1, 2), m(p, 2, 0)]
        mu = [m(uv, 0, 1), m(uv, 1, 2), m(uv, 2, 0)]
        mc = [m(c, 0, 1), m(c, 1, 2), m(c, 2, 0)]
        for tri in ((0, 'a', 'c'), ('a', 1, 'b'), ('c', 'b', 2), ('a', 'b', 'c')):
            pick = lambda arr, mid, v: arr[v] if isinstance(v, int) else mid['abc'.index(v)]
            stack.append((np.array([pick(p, mp, v) for v in tri]), np.array([pick(uv, mu, v) for v in tri]),
                          np.array([pick(c, mc, v) for v in tri]), o, d + 1))
    if not oP:
        return P, UV, COL, ORD
    return np.array(oP), np.array(oU), np.clip(np.array(oC), 0, 255).astype(np.uint8), np.array(oO)


_COVER_W = np.array([[1/3, 1/3, 1/3], [.8, .1, .1], [.1, .8, .1], [.1, .1, .8],
                     [.45, .45, .1], [.1, .45, .45], [.45, .1, .45]])


def n64_filter(g, vtx, pos, grid, thr, keep_below):
    """Keep the N64 triangles of one room DL that XBLA has no surface for.

    XBLA's Dam background lacks some N64 geometry outright (the backdrop
    mountain cards, texnums 948/949, and the reservoir water 1511, which XBLA
    draws from a separate stride-36 buffer), so replacing a whole room left
    holes.  A triangle is kept when fewer than `keep_below` of its sample
    points lie within `thr` of any XBLA triangle.  Returns the DL words up to
    (not including) G_ENDDL with dropped tri4 slots zeroed and fully dropped
    tri4 commands removed, or None when nothing is kept; plus (kept, total)."""
    words = [g[k:k + 8] for k in range(0, len(g) - 7, 8)]
    buf = [None] * 64; tris = []          # (word index, slot, world tri)
    for k, w in enumerate(words):
        w0, w1 = struct.unpack('>II', w); op = w0 >> 24
        if op == 0xB8: words = words[:k]; break
        if op == 0x04:
            par = (w0 >> 16) & 0xFF; n = (par >> 4) + 1; v0 = par & 15; o = w1 & 0xFFFFFF
            for j in range(n):
                x, y, z = struct.unpack_from('>hhh', vtx, o + 16 * j)
                buf[v0 + j] = (x + pos[0], y + pos[1], z + pos[2])
        elif op == 0xB1:
            for s in range(4):
                a, b, c = (w1 >> 8 * s) & 15, (w1 >> (8 * s + 4)) & 15, (w0 >> 4 * s) & 15
                if a == b == c == 0 or not (buf[a] and buf[b] and buf[c]): continue
                tris.append((k, s, (buf[a], buf[b], buf[c])))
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


def emit_room(seg, ri, P, UV, COL, ORD, slot_of_ord, texinfo, gain, flipv, n64prim=None, vbase=b'', clampv=None):
    """Return (vertex_blob_raw, dl_raw, stats) for room ri.  Each XBLA ordinal
    draws through its own slot texnum; alpha-bearing textures form a second
    group with ALPHACMP enabled (the room's own othermode plus the test bit,
    alpha ref from the room's word or 0x80).  `n64prim` (kept N64 DL words,
    see n64_filter) is drawn first; `vbase` (the room's N64 vertex blob) then
    sits at the start of the vertex blob so those words' G_VTX stay valid."""
    pos = seg.rooms[ri][3]
    g0 = inflate(seg.d, seg.rooms[ri][1])
    words = [g0[k:k + 8] for k in range(0, len(g0), 8)]
    head = []; c0w0 = {}; b0w0 = None; room_om = 0
    for w in words:
        op = w[0]
        if op == 0xB1: break
        if op == 0xC0:
            c0w0.setdefault('w0', w[:4]); continue
        if op == 0xBA:
            # keep it in the head too: opaque groups must not inherit the
            # previous room's othermode-H (cycle type, TLUT, filter, LOD)
            b0w0 = w[:4]; room_om = struct.unpack('>I', w[4:8])[0]
            if w[:4] == bytes.fromhex('ba001001'):
                w = w[:4] + bytes(4)   # TEXTLOD -> G_TL_TILE: slot textures have no mips
        if op == 0x04: continue
        head.append(w)
    tw0 = c0w0.get('w0', bytes.fromhex('c0080002'))
    # Slot texnums carry N64 placeholder data, so a MIPMAP (type 2) command
    # builds its lower mips from garbage and the surface flips with distance.
    # Use TEXTURETYPE_TILE (3): one image, which the pack then replaces.
    tw0 = tw0[:3] + bytes([(tw0[3] & ~7) | 3])
    if b0w0 is None:
        b0w0 = bytes.fromhex('ba001402')
    g = np.array(gain, float)
    for ch in range(3):
        COL[:, :, ch] = np.clip(COL[:, :, ch] * g[ch], 0, 255).astype(np.uint8)
    # the room's own combiner / render mode (head), the base of the cutout state
    cc_w0, cc_w1 = 0xFC26A004, 0x1FFC93FC
    rm_l = 0x0C182078                                 # G_RM_AA_ZB_OPA_SURF (Dam's common mode)
    for w in head:
        if w[0] == 0xFC: cc_w0, cc_w1 = struct.unpack('>II', w)
        if w[:4] == bytes.fromhex('b900031d'): rm_l = struct.unpack('>I', w[4:8])[0]
    vbuf = bytearray(vbase); dl = bytearray(n64prim or b'') + b''.join(head)
    # XBLA winding does not follow the N64 convention per face (~20% of matched
    # faces are opposite), so draw both sides: G_CLEARGEOMETRYMODE CULL_FRONT|BACK
    dl += struct.pack('>II', 0xB6000000, 0x00003000)
    nv = len(vbase) // 16; nt = 0; dropped = 0; drop_tex = drop_st = drop_xyz = 0; alpha_swapped = False

    def group(tns, alpha):
        nonlocal dl, nv, nt, dropped, alpha_swapped, drop_st, drop_xyz
        for o, sel in tns:
            info = texinfo[o]
            W, H = info['w'], info['h']
            # t clamped for a cut-out kept within one repeat (clamp_cutouts):
            # bits 20-21 of the texture word are t's mode, 1 = clamp (Dab)
            cw0 = tw0 if o not in (clampv or {}) else struct.pack('>I', struct.unpack('>I', tw0)[0] | 0x00100000)
            dl += cw0 + struct.pack('>I', slot_of_ord[info['ord']])
            if alpha and not alpha_swapped:
                # Cutout (G_RM_AA_ZB_TEX_EDGE): the room's render mode plus
                # CVG_X_ALPHA, so fast3d discards texels with alpha < 0.5; and
                # the room's colour combiner with the alpha path replaced by
                # TEXEL0 (cycle 0) -> COMBINED (cycle 1).  The vanilla rooms'
                # alpha output is SHADE, which is why the old write (and
                # G_AC_THRESHOLD alone) showed black backgrounds / no foliage.
                dl += struct.pack('>II', cc_w0 & ~((7 << 12) | (7 << 9)) | (7 << 12) | (7 << 9),
                                  cc_w1 & ~((7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 7)
                                  | (7 << 21) | (7 << 18) | (7 << 12) | (1 << 9) | (7 << 3) | 0)
                dl += struct.pack('>II', 0xB900031D, rm_l | 0x1000)
                alpha_swapped = True
            batch, tris = {}, []

            def flush():
                nonlocal dl, nv, nt
                if not tris: return
                n = len(batch)
                first = len(vbuf)
                for key in batch:
                    vbuf.extend(struct.pack('>hhhhhh4B', *key))
                dl += struct.pack('>BBHI', 0x04, (n - 1) << 4, n * 16, 0x0E000000 + first)
                for j in range(0, len(tris), 4):
                    grp = tris[j:j + 4] + [(0, 0, 0)] * (4 - len(tris[j:j + 4]))
                    w0 = 0xB1000000 | (grp[3][2] << 12) | (grp[2][2] << 8) | (grp[1][2] << 4) | grp[0][2]
                    w1 = 0
                    for q in range(4): w1 |= (grp[q][0] << (8 * q)) | (grp[q][1] << (8 * q + 4))
                    dl += struct.pack('>II', w0, w1)
                nv += n; nt += len(tris)
                batch.clear(); tris.clear()
            def tri_keys(k, u0, v0):
                """-> (keys, reason): reason None, 'xyz' or 'st'."""
                keys = []
                for q in range(3):
                    x, y, z = P[k][q] - pos
                    u = UV[k][q, 0] - u0; v = UV[k][q, 1] - v0
                    if flipv: v = -(UV[k][q, 1] - np.floor(UV[k][:, 1].max()))
                    s, t = round(u * W * 32), round(v * H * 32)
                    if not all(abs(c) < 32767 for c in (x, y, z)):
                        return None, 'xyz'
                    if not (-32768 <= s <= 32767 and -32768 <= t <= 32767):
                        return None, 'st'
                    c = COL[k][q]
                    keys.append((s16(x), s16(y), s16(z), 0, s, t, int(c[0]), int(c[1]), int(c[2]), int(c[3])))
                return keys, None

            # s/t are centred per BATCH: one whole-repeat offset for every tri
            # of a G_VTX batch while they fit, so neighbours share vertices
            # (per-tri centring gave shared corners different s/t keys and
            # ~2.2 verts/tri).  A tri that does not fit the batch offset starts
            # a new batch centred on its own span midpoint, so
            # |s|,|t| <= (span/2 + 0.5) repeats -- the bound split_fit sizes for.
            boff = None
            for k in sel:
                own = (np.round((UV[k][:, 0].min() + UV[k][:, 0].max()) / 2),
                       clampv[o] if o in (clampv or {}) else np.round((UV[k][:, 1].min() + UV[k][:, 1].max()) / 2))
                keys, why = tri_keys(k, *boff) if boff is not None else (None, 'st')
                if keys is not None and len(set(batch) | set(keys)) > 15:
                    keys = None
                if keys is None:
                    flush(); boff = own
                    keys, why = tri_keys(k, *boff)
                if keys is None:
                    dropped += 1
                    if why == 'xyz': drop_xyz += 1
                    else: drop_st += 1
                    continue
                idx = []
                for kk in keys:
                    if kk not in batch: batch[kk] = len(batch)
                    idx.append(batch[kk])
                tris.append(tuple(idx))
            flush()

    opaque = collections.defaultdict(list); alpha = collections.defaultdict(list)
    for k in range(len(ORD)):
        o = int(ORD[k])
        if o < 0 or o not in texinfo:
            dropped += 1; drop_tex += 1; continue
        (alpha if texinfo[o]['alpha'] else opaque)[o].append(k)
    group(sorted(opaque.items()), False)
    group(sorted(alpha.items()), True)
    if alpha_swapped:   # leave the room's state as its head set it
        dl += struct.pack('>II', cc_w0, cc_w1) + struct.pack('>II', 0xB900031D, rm_l)
    dl += struct.pack('>II', 0xB8000000, 0)
    return bytes(vbuf), bytes(dl), dict(verts=nv, tris=nt, dropped=dropped, drop_tex=drop_tex, drop_st=drop_st, drop_xyz=drop_xyz,
                                        opaque_tex=len(opaque), alpha_tex=len(alpha), alpha_dl=alpha_swapped)


def rebuild(seg, repl):
    """repl: {room: (vtx_raw, dl_raw, sec_raw|None)} -> new seg bytes (primary DL
    replaced; secondary replaced by sec_raw, or dropped when None)."""
    d = seg.d
    blobs = {}
    for ri, (p, pr, se, pos) in enumerate(seg.rooms):
        if ri in repl:
            blobs[p] = deflate(repl[ri][0])
            blobs[pr] = deflate(repl[ri][1])
            if se: blobs[se] = deflate(repl[ri][2]) if repl[ri][2] else b''
    pre = bytearray(d[:seg.prefix_end])
    newoff = {}
    body = bytearray()
    base = seg.prefix_end
    for off in sorted(seg.size):
        data = blobs.get(off, seg.blob(off))
        if data == b'' : newoff[off] = 0; continue
        newoff[off] = base + len(body)
        body += data + b'\0' * (-len(data) % 4)
    for ri, (p, pr, se, pos) in enumerate(seg.rooms):
        o = seg.table + 24 * ri
        for k, v in enumerate((p, pr, se)):
            nv = newoff.get(v, 0) if v else 0
            struct.pack_into('<I', pre, o + 4 * k, (0x0F000000 | nv) if nv else 0)
    if len(body) + base > 0x0F000000:
        raise SystemExit('rebuild: body %d exceeds the 24-bit blob-offset range' % len(body))
    return bytes(pre) + bytes(body)


# ------------------------------------------------------------------ driver
def common(a):
    man = read_manifest(os.path.join(a.pccg, 'manifest.csv'))
    big = open(os.path.join(a.pccg, 'pccg.bin'), 'rb').read()
    off, size = man[a.seg]
    seg = Seg(big[off:off + size])
    return man, big, seg


def cmd_analyze(a):
    man, big, seg = common(a)
    rooms = room_n64(seg)
    grid, X64, R64, T64 = build_grid(rooms)
    path = os.path.join(a.dump, 'new', 'background', a.level, 'default.bin')
    uvs, src, hits = level_uv_scale(Caff(path), a.level)
    print('uv scale 1/%d (%s, literals %s)' % (uvs, src, hits))
    P, UV, COL, ORD, c = xbla_mesh(path, uvscale=uvs)
    print('xbla new triangles', len(P), 'n64 rooms', len(rooms), 'n64 tris', len(T64))
    room, how = assign(P, rooms, grid, X64, R64)
    np.savez_compressed(a.out, room=room, how=how)
    print('assigned by nearest N64 triangle:', int((how == 1).sum()), ' by nearest N64 surface:', int((how == 2).sum()),
          ' by nearest room box:', int((how == 3).sum()), ' unassigned:', int((how == 0).sum()))
    cnt = collections.Counter(room[room > 0].tolist())
    w = csv.writer(sys.stdout); w.writerow(['room', 'xbla_tris', 'n64_tris', 'pos', 'has_sec'])
    for i, n in sorted(cnt.items()):
        w.writerow([i, n, len(rooms[i]['T']), ' '.join('%d' % x for x in seg.rooms[i][3]), int(bool(seg.rooms[i][2]))])


FADE_ALPHA = 0xF0        # Dab's gebeanstage.c: a vertex alpha below this fades the triangle


def clamp_cutouts(UV, COL, ORD, room, texinfo):
    """Dab's clampCutouts() (gebeanstage.c): a cut-out picture whose triangles
    keep v within one repeat draws with t clamped, or the filter at its clear
    edge wraps round to the far edge (a line of opaque texels along the top of
    a card).  So does a fading picture (any vertex alpha < FADE_ALPHA) whose v
    starts at a repeat and runs on less than half past it, if the picture's
    first and last rows differ in mean alpha by 0x80 or more.  -> {ordinal:
    whole-repeat v shift}.  Not ported: his `blend` (blended-pass material)
    half of triFades(), which needs the material's render state."""
    out = {}
    use = room > 0
    for o, info in texinfo.items():
        if not info.get('alpha'):
            continue
        m = use & (ORD == o)
        if not m.any():
            continue
        v = UV[m][:, :, 1]
        vmin, vmax = float(v.min()), float(v.max())
        k = np.floor(vmin + 1.0 / 2048.0)
        fades = bool((COL[m][:, :, 3] < FADE_ALPHA).any())
        first, last = info.get('edge', (255, 255))
        if vmax <= k + 1.0 + 1.0 / 2048.0 or (fades and vmin <= k + 1.0 / 2048.0 and vmax < k + 1.5
                                              and abs(first - last) >= 0x80):
            out[o] = float(k)
    return out


WATER_TEXNUM = 1511      # GoldenEye's Dam/Complex water picture (tex.c animates it)
WATER_ORD = 200000       # ordinal key space for water pictures (never an XBLA texture ordinal)


def cmd_emit(a):
    import PIL.Image as Image
    man, big, seg = common(a)
    rooms = room_n64(seg)
    path = os.path.join(a.dump, 'new', 'background', a.level, 'default.bin')
    uvs, src, hits = level_uv_scale(Caff(path), a.level)
    print('uv scale 1/%d (%s, literals %s)' % (uvs, src, hits))
    wl = []
    P, UV, COL, ORD, c = xbla_mesh(path, uvscale=uvs, water=wl)
    WAT = np.concatenate(wl) if wl else np.zeros(len(P), bool)
    z = np.load(a.assign)
    room = z['room']
    # Water (stride 36) is not in the assignment (made without it): place it in
    # the room(s) that hold the N64 water (texnum 1511, room 35 on Dam), by the
    # nearest N64 water triangle, and draw it on texnum 1511 itself so tex.c's
    # 1511 water motion still runs; its picture is served as <stage>/1511.png.
    water_ord = {}
    if WAT.any():
        from scipy.spatial import cKDTree
        wt = [(ri, t) for ri, r in rooms.items() if len(r['T']) for t in r['T'][r['X'] == WATER_TEXNUM]]
        if not wt:
            raise SystemExit('emit: XBLA water present but no N64 room uses texnum %d' % WATER_TEXNUM)
        _, nn = cKDTree(np.array([t.mean(0) for _, t in wt])).query(P[WAT].mean(1))
        wroom = np.array([wt[j][0] for j in nn])
        assert len(room) == (~WAT).sum(), 'assignment does not match the non-water triangle count'
        full = np.zeros(len(P), int); full[~WAT] = room; full[WAT] = wroom; room = full
        for o in sorted({int(x) for x in ORD[WAT].tolist()}):
            water_ord[o] = WATER_ORD + o
        ORD = ORD.copy(); ORD[WAT] = [water_ord[int(o)] for o in ORD[WAT]]
        print('water: %d tris -> rooms %s, pictures %s, drawn on texnum %d'
              % (int(WAT.sum()), dict(collections.Counter(wroom.tolist())), sorted(water_ord), WATER_TEXNUM))
    # XBLA textures actually used by the geometry -> slots (census output).
    # Ordinals that never appear in the same room may share a slot (first-fit
    # graph colouring over the per-room co-occurrence graph); ordinals that
    # do co-occur always get distinct slots.
    used_ord = sorted({int(o) for o in ORD[room > 0].tolist() if 0 <= o < 100000})
    slots = [int(r['slot']) for r in csv.DictReader(open(a.slots)) if r.get('slot')]
    # The renderer normalises s/t by the slot dummy's tile size, not the pack
    # image's, so s/t are emitted in dummy texels.  A non-power-of-two dummy
    # gets the RC3 mask fold (part of every repeat clamped to an edge streak)
    # and a tiny one (1x1) turns any UV error into a flat colour: use only
    # power-of-two dummies of at least 16 texels a side.
    rom = open(a.rom, 'rb').read()
    rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(a.imagelist) if l.strip()]
    p2 = lambda v: v >= 16 and v & (v - 1) == 0
    sdim = {t: slot_dims(rom, rows, t) for t in slots}
    # Dab's stand-ins are all 32x32 (XBLATEX_TILE), s/t = UV * 32 * 32: use
    # exactly that, not whatever power-of-two size a free slot happens to be
    slots = [t for t in slots if sdim[t] == (32, 32)]
    room_ords = collections.defaultdict(set)
    for ri, o in zip(room.tolist(), ORD.tolist()):
        if ri > 0 and 0 <= o < 100000:   # water ordinals draw on their own texnum
            room_ords[ri].add(o)
    adj = {o: set() for o in used_ord}
    for s in room_ords.values():
        lst = sorted(s)
        for i in range(len(lst)):
            for j in range(i + 1, len(lst)):
                adj[lst[i]].add(lst[j]); adj[lst[j]].add(lst[i])
    color = {}
    for o in used_ord:
        k = 0
        while k in {color[n] for n in adj[o] if n in color}:
            k += 1
        color[o] = k
    if max(color.values()) >= len(slots):
        raise SystemExit('emit: co-occurring ordinals need %d slots, census gave %d'
                         % (max(color.values()) + 1, len(slots)))
    if len(slots) >= len(used_ord):
        # enough free texnums: one per ordinal, so no ordinal draws another's picture
        slot_of_ord = {o: slots[n] for n, o in enumerate(sorted(used_ord))}
    else:
        slot_of_ord = {o: slots[color[o]] for o in used_ord}
    print('ordinals', len(used_ord), '-> distinct slots', len({slot_of_ord[o] for o in used_ord}),
          '(%d shared pairs)' % (len(used_ord) - len({slot_of_ord[o] for o in used_ord})))
    # per-ordinal texture facts: size, alpha, decoded image
    texhdr = {n: h for n, h in enumerate(x360tex.read_textures(c))}
    texinfo = {}
    tdir = os.path.join(a.pack, 'textures', str(a.stage))
    os.makedirs(tdir, exist_ok=True)
    for o in used_ord:
        h = texhdr[o]
        if h['gpu'] is None:
            continue
        if os.path.exists(os.path.join(tdir, '%04d.png' % slot_of_ord[o])):
            print('ordinal', o, 'shares slot', slot_of_ord[o], 'with an earlier ordinal (draws its picture)')
            texinfo[o] = dict(ord=o, w=sdim[slot_of_ord[o]][0], h=sdim[slot_of_ord[o]][1], alpha=False)
            continue
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        alpha = bool(np.any(img[:, :, 3] < 255)) if img.shape[2] == 4 else False
        im = Image.fromarray(img)
        if a.flipimg: im = im.transpose(Image.FLIP_TOP_BOTTOM)
        im.save(os.path.join(tdir, '%04d.png' % slot_of_ord[o]))
        sw, sh = sdim[slot_of_ord[o]]
        a4 = img[:, :, 3] if img.shape[2] == 4 else np.full(img.shape[:2], 255, np.uint8)
        texinfo[o] = dict(ord=o, w=sw, h=sh, alpha=alpha,   # w/h: dummy tile, the s/t unit
                          edge=(int(a4[0].mean()), int(a4[-1].mean())))
        print('ordinal', o, '-> slot', slot_of_ord[o], '%dx%d' % (h['w'], h['h']), 'tile %dx%d' % (sw, sh),
              'alpha' if alpha else 'opaque')
    if water_ord:
        if len(water_ord) > 1:
            raise SystemExit('emit: %d water pictures; one texnum (%d) can serve only one' % (len(water_ord), WATER_TEXNUM))
        (o, wo), = water_ord.items()
        h = texhdr[o]
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        im = Image.fromarray(img)
        if a.flipimg: im = im.transpose(Image.FLIP_TOP_BOTTOM)
        im.save(os.path.join(tdir, '%04d.png' % WATER_TEXNUM))
        sw, sh = slot_dims(rom, rows, WATER_TEXNUM)
        slot_of_ord[wo] = WATER_TEXNUM
        # drawn with the room's opaque state like the N64 water; the picture's
        # alpha (~160) is the XBLA shader's blend input, not a cutout
        texinfo[wo] = dict(ord=wo, w=sw, h=sh, alpha=False)
        print('water picture: ordinal', o, '%dx%d' % (h['w'], h['h']), '-> texnum', WATER_TEXNUM, 'tile %dx%d' % (sw, sh))
    clampv = clamp_cutouts(UV, COL, ORD, room, texinfo)
    print('t-clamped cut-outs (ordinal: v shift):', clampv)
    if a.rooms == 'all':
        want = [i for i in range(1, len(seg.rooms) - 1) if seg.rooms[i][0]]
    else:
        want = [int(x) for x in a.rooms.split(',')]
    # one grid over every placed XBLA triangle: an N64 triangle with no XBLA
    # surface near it stays in the converted room (see n64_filter)
    cover = xs.Grid(P[room > 0], cell=512.0, pad=a.n64cover) if a.n64cover > 0 else None
    repl, report = {}, {}
    for ri in want:
        sel = np.nonzero((room == ri) & (ORD >= 0))[0]
        if not len(sel):
            report[ri] = dict(kept='n64'); continue
        Pk, UVk, Ck, Ok = P[sel], UV[sel], COL[sel].copy(), ORD[sel]
        Pk, UVk, Ck, Ok = split_fit(Pk, UVk, Ck, Ok, texinfo)
        gain = color_gain(rooms[ri]['C'], Ck[:, :, :3].reshape(-1, 3))
        fp = fs = None; kp = ks = (0, 0); v64 = b''
        if cover is not None:
            p0, pr0, se0, pos0 = seg.rooms[ri]
            v64 = inflate(seg.d, p0)
            fp, kp = n64_filter(inflate(seg.d, pr0), v64, pos0, cover, a.n64cover, a.n64keep)
            if se0:
                fs, ks = n64_filter(inflate(seg.d, se0), v64, pos0, cover, a.n64cover, a.n64keep)
        vbase = v64 if (fp or fs) else b''
        vtx, dl, st = emit_room(seg, ri, Pk, UVk, Ck, Ok, slot_of_ord, texinfo, gain, a.flipv, fp, vbase, clampv)
        st['n64_kept'] = kp[0] + ks[0]; st['n64_kept_sec'] = ks[0]
        if a.maxverts and st['verts'] > a.maxverts:
            # over the runtime room-buffer budget: keep the N64 room rather than overrun it
            report[ri] = dict(kept='n64', over_budget=st['verts'])
            print('room', ri, 'kept n64: %d verts > --maxverts %d' % (st['verts'], a.maxverts))
            continue
        repl[ri] = (vtx, dl, fs + struct.pack('>II', 0xB8000000, 0) if fs else None)
        st['xbla_tris'] = int(len(sel)); st['n64_tris'] = len(rooms[ri]['T'])
        st['gain'] = ['%.2f' % x for x in gain]
        report[ri] = st
        print('room', ri, st)
    newseg = rebuild(seg, repl)
    print('seg bytes: n64 %d -> xbla %d' % (len(seg.d), len(newseg)))
    off, size = man[a.seg]
    pad = (-len(big)) % 16
    out = big + b'\0' * pad
    noff = len(out); out += newseg
    man2 = dict(man); man2[a.seg] = (noff, len(newseg))
    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, 'pccg.bin'), 'wb').write(out)
    with open(os.path.join(a.out, 'manifest.csv'), 'w', newline='') as f:
        w = csv.writer(f); w.writerow(['name', 'offset', 'size'])
        for k, (o, s) in man2.items(): w.writerow([k, o, s])
    print('converted rooms:', sum(1 for v in report.values() if v.get('xbla_tris')),
          'kept n64:', sum(1 for v in report.values() if v.get('kept') == 'n64'),
          'of', len(want), 'wanted; slots used', len(used_ord),
          '; n64 tris kept in converted rooms:', sum(v.get('n64_kept', 0) for v in report.values()))


def stream_stats(c):
    """Linear scan of the stage stream: draws per vertex stride, 0x0c records."""
    data, st = xs._pool(c, '.data'), xs._pool(c, '.stream')
    ub = lambda b, o: struct.unpack('>I', b[o:o + 4])[0]
    end = min(ub(st, 4), len(st)); pc = 0x24; vb = 0
    strides = collections.Counter(); n0c = 0
    while pc + 4 <= end:
        tag = ub(st, pc); size, typ = tag >> 16, (tag >> 8) & 0xff
        if size < 4 or pc + size > len(st): break
        if typ == 0x2e and size >= 12: vb = ub(st, pc + 8)
        elif typ == 0x0c: n0c += 1
        elif typ in (0x01, 0x30) and vb + 4 <= len(data): strides[ub(data, vb)] += 1
        pc += size
    return strides, n0c


def cmd_levels(a):
    """Per-level census: UV scale + source, stride-36 (water) draws, 0x0c records."""
    root = os.path.join(a.dump, 'new', 'background')
    w = csv.writer(sys.stdout)
    w.writerow(['level', 'uv_scale', 'source', 'lit128', 'lit256', 'table', 'draws', 'stride36_draws', 'rec0x0c'])
    for lv in sorted(os.listdir(root)):
        f = os.path.join(root, lv, 'default.bin')
        if lv.endswith('_hits') or not os.path.exists(f): continue
        c = Caff(f)
        n, src, hits = level_uv_scale(c, lv)
        strides, n0c = stream_stats(c)
        w.writerow([lv, n, src, hits[128], hits[256], UV_TABLE.get(lv, 1024), sum(strides.values()), strides.get(36, 0), n0c])


def cmd_verify(a):
    """The gate every emit is checked against (offline, no game window):
    per-reason drop totals from the emit log, unpacked room-set size vs the
    budget, and an independent decode of the emitted seg (triangle and
    per-texnum counts).  Exit 1 on any drop or an over-budget room set."""
    import ast
    tot = collections.Counter(); rooms_conv = 0
    if a.log:
        for line in open(a.log, encoding='utf-8', errors='replace'):
            m = re.match(r'room (\d+) (\{.*\})', line)
            if m:
                d = ast.literal_eval(m.group(2)); rooms_conv += 1
                for k in ('dropped', 'drop_st', 'drop_xyz', 'drop_tex', 'verts', 'tris', 'n64_kept'):
                    tot[k] += d.get(k, 0)
        print('emit log: %d converted rooms, %s' % (rooms_conv, dict(tot)))
    man, big, seg = common(a)
    size = mx = 0
    for ri, (p, pr, se, pos) in list(enumerate(seg.rooms))[1:-1]:
        n = sum(len(inflate(seg.d, o)) for o in (p, pr, se) if o)
        size += n; mx = max(mx, n)
    rooms = room_n64(seg)
    X = np.concatenate([r['X'] for r in rooms.values() if len(r['T'])])
    print('seg: rooms unpacked %.3f MB (budget %.2f MB), largest room %d KB' % (size / 1e6, a.budget, mx // 1024))
    print('seg decode: %d tris; texnums %s' % (len(X), collections.Counter(X.tolist()).most_common(a.top)))
    bad = tot['dropped'] > 0 or size / 1e6 > a.budget
    print('VERIFY', 'FAIL' if bad else 'PASS')
    sys.exit(1 if bad else 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    for n in ('analyze', 'emit'):
        p = sp.add_parser(n)
        p.add_argument('--pccg', required=True, help='data/pccg-<region> dir with pccg.bin + manifest.csv (read only)')
        p.add_argument('--dump', required=True, help='Bean/files directory')
        p.add_argument('--seg', default='bg/bg_dam_all_p.seg', help='manifest name of the level seg')
        p.add_argument('--level', default='dam', help='XBLA level dir name')
    c = sp.add_parser('census')
    c.add_argument('--pccg', required=True)
    c.add_argument('--imagelist', required=True)
    c.add_argument('--rom', required=True)
    c.add_argument('--texnumd', help='GE_TEXNUMDUMP log (model texnums)')
    c.add_argument('--keep', default='bg/bg_dam_all_p.seg', help='level seg allowed to keep using its texnums')
    c.add_argument('--out', required=True, help='free-slots csv')
    sp.choices['analyze'].add_argument('--out', required=True, help='assignment .npz')
    e = sp.choices['emit']
    e.add_argument('--assign', required=True); e.add_argument('--rooms', default='all', help='"all" or comma list')
    e.add_argument('--slots', required=True, help='free-slot csv from census')
    e.add_argument('--rom', required=True, help='ROM (slot dummy sizes)')
    e.add_argument('--imagelist', required=True)
    e.add_argument('--stage', type=int, default=33, help='level stage number (pack override dir)')
    e.add_argument('--out', required=True, help='output pccg dir (modified copy)')
    e.add_argument('--pack', required=True, help='texture pack dir (mods/<name>)')
    e.add_argument('--maxverts', type=int, default=9000)
    e.add_argument('--n64cover', type=float, default=30.0,
                   help='keep N64 tris with no XBLA surface within this distance (0 = replace whole rooms)')
    e.add_argument('--n64keep', type=float, default=0.5, help='keep when the covered sample fraction is below this')
    e.add_argument('--flipv', action='store_true'); e.add_argument('--flipimg', action='store_true')
    lv = sp.add_parser('levels'); lv.add_argument('--dump', required=True, help='Bean/files directory')
    vf = sp.add_parser('verify', help='gate: drops, room-set budget, independent seg decode')
    vf.add_argument('--pccg', required=True, help='emitted pccg dir (emit --out)')
    vf.add_argument('--seg', default='bg/bg_dam_all_p.seg')
    vf.add_argument('--log', help='emit stdout log (per-room stats lines)')
    vf.add_argument('--budget', type=float, default=4.4, help='MB; 4.4 = -ma275 x 16 (GE_BIGDRAM=1 GE_ROOMPOOL=16)')
    vf.add_argument('--top', type=int, default=12)
    a = ap.parse_args()
    {'analyze': cmd_analyze, 'emit': cmd_emit, 'census': cmd_census, 'levels': cmd_levels, 'verify': cmd_verify}[a.cmd](a)


if __name__ == '__main__':
    main()
