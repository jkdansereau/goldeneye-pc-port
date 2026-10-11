#!/usr/bin/env python3
"""XBLA ("Bean") level geometry -> N64 PC bg sidecar rooms (Dam spike, offline data route only).

  analyze : assign every XBLA `new\\` Dam triangle to an N64 room, print per-room counts.
  emit    : rebuild bg_dam_all_p.seg inside a copy of pccg.bin with chosen rooms' geometry replaced by XBLA
            triangles (vertices, UVs rescaled to the carrier N64 texture, DLs) and write the carrier
            textures as a texture-pack folder.  The game's unmodified loader draws the result.

All paths are arguments; nothing from the XBLA dump or the ROM is written into the repo.
Needs numpy + PIL.  See docs/dev/XBLA-ROOMS.md.
"""
import argparse, csv, os, struct, sys, zlib, collections
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from caff import Caff
import x360tex
import xbla_spatial as xs

SEG_NAME = 'bg/bg_dam_all_p.seg'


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
    """Per room: world triangles, texnum list, DL first-c0 words, local vertex bounds."""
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
        out[i] = dict(T=np.array(T, float).reshape(-1, 3, 3), X=np.array(X, int))
    return out


# ------------------------------------------------------------------ XBLA triangles with UVs
def xbla_mesh(path):
    """Rendergraph walk (same as xbla_spatial.xbla_triangles) but also returns UV + colour per vertex.
    Returns P[N,3,3] f64, UV[N,3,2] f64 (units of one texture repeat), COL[N,3,4] u8 (RGBA), ORD[N]."""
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
            if stride in (24, 32) and off + size <= len(gpu):
                n = size // stride
                raw = np.frombuffer(gpu, np.uint8, count=n * stride, offset=off).reshape(n, stride)
                pos = np.frombuffer(raw[:, :12].tobytes(), '>f4').reshape(n, 3).astype(np.float64)
                uv = np.frombuffer(raw[:, 16:20].tobytes(), '>i2').reshape(n, 2).astype(np.float64) / 1024.0
                col = raw[:, stride - 4:]            # last 4 bytes: A R G B (verified on samples: ff + rgb)
                rgba = np.stack([col[:, 1], col[:, 2], col[:, 3], col[:, 0]], 1)
                r = (pos, uv, rgba)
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
        pc += size
    cat = lambda L, s: np.concatenate(L) if L else np.zeros(s)
    return cat(outP, (0, 3, 3)), cat(outU, (0, 3, 2)), cat(outC, (0, 3, 4)).astype(np.uint8), cat(outO, (0,)).astype(int), c


# ------------------------------------------------------------------ room assignment
def assign(P, rooms, grid, X64, R64):
    """Return room index per triangle (0 = unassigned) and method (1 nearest agreeing N64 tri, 2 AABB, 0 none)."""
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
    # method 2: smallest N64-room AABB containing the centroid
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
    return room, how


def build_grid(rooms):
    T = np.concatenate([r['T'] for r in rooms.values()])
    X = np.concatenate([r['X'] for r in rooms.values()])
    R = np.concatenate([np.full(len(r['T']), i) for i, r in rooms.items()])
    k = X >= 0
    T, X, R = T[k], X[k], R[k]
    return xs.Grid(T), X, R, T


# ------------------------------------------------------------------ N64 texture dims
def n64_tex_dims(rom_path, imagelist, texnum):
    rom = open(rom_path, 'rb').read()
    rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(imagelist) if l.strip()]
    off, size = rows[texnum]
    b = rom[off:off + 64]
    ctrl = b[0]
    if (ctrl >> 6) & 1:                       # zlib: fmt, ncol-1, palette (2B each), then w, h
        fmt = b[1]; ncol = b[2] + 1
        pal = ncol * 2 if fmt >= 9 else 0
        return b[3 + pal], b[4 + pal]
    v = (b[1] << 16) | (b[2] << 8) | b[3]
    return (v >> 12) & 0xFF, (v >> 4) & 0xFF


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


# ------------------------------------------------------------------ DL emit
def s16(x):
    return int(max(-32768, min(32767, round(x))))


def emit_room(seg, ri, P, UV, COL, tex_of_tri, dims, flipv):
    """Return (vertex_blob_raw, dl_raw, stats) for room ri."""
    pos = seg.rooms[ri][3]
    # template header from the room's own primary DL
    g0 = inflate(seg.d, seg.rooms[ri][1])
    words = [g0[k:k + 8] for k in range(0, len(g0), 8)]
    head = []; c0w0 = {}
    for w in words:
        op = w[0]
        if op == 0xB1: break
        if op in (0x04, 0xC0):
            if op == 0xC0: c0w0.setdefault('w0', w[:4])
            continue
        head.append(w)
    tw0 = c0w0.get('w0', bytes.fromhex('c0080002'))
    vbuf = bytearray(); dl = bytearray(b''.join(head))
    nv = nt = 0; dropped = 0
    for tn in sorted(set(tex_of_tri.tolist())):
        sel = np.nonzero(tex_of_tri == tn)[0]
        W, H = dims(tn)
        dl += tw0 + struct.pack('>I', tn)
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
        for k in sel:
            u0 = np.floor(UV[k][:, 0].min()); v0 = np.floor(UV[k][:, 1].min())
            keys = []
            bad = False
            for q in range(3):
                x, y, z = P[k][q] - pos
                u = UV[k][q, 0] - u0; v = UV[k][q, 1] - v0
                if flipv: v = -(UV[k][q, 1] - np.floor(UV[k][:, 1].max()))
                s, t = round(u * W * 32), round(v * H * 32)
                if not (-32768 <= s <= 32767 and -32768 <= t <= 32767 and all(abs(c) < 32767 for c in (x, y, z))):
                    bad = True; break
                c = COL[k][q]
                keys.append((s16(x), s16(y), s16(z), 0, s, t, int(c[0]), int(c[1]), int(c[2]), int(c[3])))
            if bad: dropped += 1; continue
            if len(set(batch) | set(keys)) > 15: flush()
            idx = []
            for kk in keys:
                if kk not in batch: batch[kk] = len(batch)
                idx.append(batch[kk])
            tris.append(tuple(idx))
        flush()
    dl += struct.pack('>II', 0xB8000000, 0)
    return bytes(vbuf), bytes(dl), dict(verts=nv, tris=nt, dropped=dropped)


def rebuild(seg, repl):
    """repl: {room: (vtx_raw, dl_raw)} -> new seg bytes (primary DL replaced, secondary dropped)."""
    d = seg.d
    blobs = {}   # old offset -> new bytes
    for ri, (p, pr, se, pos) in enumerate(seg.rooms):
        if ri in repl:
            blobs[p] = deflate(repl[ri][0])
            blobs[pr] = deflate(repl[ri][1])
            if se: blobs[se] = b''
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
    return bytes(pre) + bytes(body)


# ------------------------------------------------------------------ driver
def common(a):
    man = read_manifest(os.path.join(a.pccg, 'manifest.csv'))
    big = open(os.path.join(a.pccg, 'pccg.bin'), 'rb').read()
    off, size = man[SEG_NAME]
    seg = Seg(big[off:off + size])
    return man, big, seg


def cmd_analyze(a):
    man, big, seg = common(a)
    rooms = room_n64(seg)
    grid, X64, R64, T64 = build_grid(rooms)
    P, UV, COL, ORD, c = xbla_mesh(os.path.join(a.dump, 'new', 'background', 'dam', 'default.bin'))
    print('xbla new triangles', len(P), 'n64 rooms', len(rooms), 'n64 tris', len(T64))
    room, how = assign(P, rooms, grid, X64, R64)
    np.savez_compressed(a.out, room=room, how=how)
    print('assigned by nearest N64 triangle:', int((how == 1).sum()), ' by room AABB:', int((how == 2).sum()),
          ' unassigned:', int((how == 0).sum()))
    cnt = collections.Counter(room[room > 0].tolist())
    w = csv.writer(sys.stdout); w.writerow(['room', 'xbla_tris', 'n64_tris', 'pos', 'has_sec'])
    for i, n in sorted(cnt.items()):
        w.writerow([i, n, len(rooms[i]['T']), ' '.join('%d' % x for x in seg.rooms[i][3]), int(bool(seg.rooms[i][2]))])


def cmd_emit(a):
    import PIL.Image as Image
    man, big, seg = common(a)
    rooms = room_n64(seg)
    grid, X64, R64, T64 = build_grid(rooms)
    P, UV, COL, ORD, c = xbla_mesh(os.path.join(a.dump, 'new', 'background', 'dam', 'default.bin'))
    z = np.load(a.assign)
    room = z['room']
    # ordinal -> carrier N64 texnum (coplanar-aware IoU vote against the whole of N64 Dam)
    res = xs.vote_all(grid, X64, P, ORD, 3.0)
    win = {}
    for o, v in res.items():
        if v['votes']:
            win[o] = max(v['votes'].items(), key=lambda kv: kv[1])[0]
    dims = DimCache(a.rom, a.imagelist)
    want = [int(x) for x in a.rooms.split(',')]
    repl, report, used = {}, {}, collections.defaultdict(float)
    for ri in want:
        sel = np.nonzero((room == ri) & (ORD >= 0))[0]
        # carrier texnum per triangle; ordinals without a vote fall back to the room's dominant N64 texnum
        dom = collections.Counter(rooms[ri]['X'][rooms[ri]['X'] >= 0].tolist()).most_common(1)[0][0]
        tn = np.array([win.get(int(o), dom) for o in ORD[sel]])
        _, area = xs.tri_normals(P[sel])
        for o, t, ar in zip(ORD[sel], tn, area): used[(int(o), int(t))] += ar
        vtx, dl, st = emit_room(seg, ri, P[sel], UV[sel], COL[sel], tn, dims, a.flipv)
        repl[ri] = (vtx, dl)
        st['xbla_tris'] = len(sel); st['n64_tris'] = len(rooms[ri]['T']); st['textures'] = len(set(tn.tolist()))
        report[ri] = st
        print('room', ri, st)
    newseg = rebuild(seg, repl)
    off, size = man[SEG_NAME]
    # sidecar rebuild: append the new seg at the end (offsets of everything else unchanged)
    pad = (-len(big)) % 16
    out = big + b'\0' * pad
    noff = len(out); out += newseg
    man2 = dict(man); man2[SEG_NAME] = (noff, len(newseg))
    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, 'pccg.bin'), 'wb').write(out)
    with open(os.path.join(a.out, 'manifest.csv'), 'w', newline='') as f:
        w = csv.writer(f); w.writerow(['name', 'offset', 'size'])
        for k, (o, s) in man2.items(): w.writerow([k, o, s])
    # carrier textures: per texnum, the XBLA ordinal with the largest area
    best = {}
    for (o, t), ar in used.items():
        if t not in best or ar > best[t][1]: best[t] = (o, ar)
    tdir = os.path.join(a.pack, 'textures'); os.makedirs(tdir, exist_ok=True)
    tex = {t['index'] if False else n: t for n, t in enumerate(x360tex.read_textures(c))}
    for t, (o, ar) in best.items():
        h = tex[o]
        if h['gpu'] is None: continue
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        im = Image.fromarray(img)
        if a.flipimg: im = im.transpose(Image.FLIP_TOP_BOTTOM)
        im.save(os.path.join(tdir, '%04d.png' % t))
        print('texnum', t, '<- xbla ordinal', o, '%dx%d' % (h['w'], h['h']), 'area %.0f' % ar)
    print('conflicts (ordinals sharing a carrier texnum, losers drawn with the winner picture):',
          sum(1 for (o, t) in used if best[t][0] != o))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    for n in ('analyze', 'emit'):
        p = sp.add_parser(n)
        p.add_argument('--pccg', required=True, help='data/pccg-<region> dir with pccg.bin + manifest.csv (read only)')
        p.add_argument('--dump', required=True, help='Bean/files directory')
    sp.choices['analyze'].add_argument('--out', required=True, help='assignment .npz')
    e = sp.choices['emit']
    e.add_argument('--assign', required=True); e.add_argument('--rooms', required=True, help='comma list of N64 room numbers')
    e.add_argument('--rom', required=True); e.add_argument('--imagelist', required=True)
    e.add_argument('--out', required=True, help='output pccg dir (modified copy)')
    e.add_argument('--pack', required=True, help='texture pack dir (mods/<name>)')
    e.add_argument('--flipv', action='store_true'); e.add_argument('--flipimg', action='store_true')
    a = ap.parse_args()
    {'analyze': cmd_analyze, 'emit': cmd_emit}[a.cmd](a)


if __name__ == '__main__':
    main()
