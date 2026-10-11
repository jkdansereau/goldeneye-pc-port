"""Load/parse pass: pccg manifest, zlib blobs, the PC-layout bg seg, N64 room
decode, per-level XBLA UV scale, and the shared driver context."""
import csv, os, struct, zlib
import numpy as np
import xbla_spatial as xs
from caff import Caff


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


def build_grid(rooms):
    T = np.concatenate([r['T'] for r in rooms.values()])
    X = np.concatenate([r['X'] for r in rooms.values()])
    R = np.concatenate([np.full(len(r['T']), i) for i, r in rooms.items()])
    k = X >= 0
    T, X, R = T[k], X[k], R[k]
    return xs.Grid(T), X, R, T


def common(a):
    man = read_manifest(os.path.join(a.pccg, 'manifest.csv'))
    big = open(os.path.join(a.pccg, 'pccg.bin'), 'rb').read()
    off, size = man[a.seg]
    seg = Seg(big[off:off + size])
    return man, big, seg
