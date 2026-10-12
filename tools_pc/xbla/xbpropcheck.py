"""Offline fit check for the XBLA HD props (port/src/xblaprops.c).

Applies a row of port/src/xblaproptable.h to the XBLA mesh (model vertex
layouts, the model's shader UV scale) and compares the fitted bounding box
with the N64 model's own display-list vertices from the ROM (op-4 node
records: vertex array @0x0C, count @0x10; s16 positions).

TODO: the N64 node scan finds no op-4 records yet (use d43_emit.build_nodes
with the header NS/NT); only the HD box prints until then.

Usage: python tools_pc/xbla/xbpropcheck.py <rom.z64> <filelist.u.csv> <xbla files dir> <PfileZ>...
"""
import math, os, re, struct, sys, zlib
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from caff import Caff
import xbla_spatial as xs
from xbla_rooms.mesh import xbla_mesh

HERE = os.path.dirname(os.path.abspath(__file__))
ROWS = {}
for l in open(os.path.join(HERE, '..', '..', 'port', 'src', 'xblaproptable.h')):
    m = re.match(r'\s*XBPROPROW\("(\w+)", "([^"]+)", (.*)\),', l)
    if m:
        v = [float(x.rstrip('f')) for x in m.group(3).split(',')]
        ROWS[m.group(1)] = (m.group(2), [int(x) for x in v[0:3]], v[3:6], v[6], v[7:10], v[10:13])

def shader_uv(c):
    g = xs._pool(c, '.gpu'); found = 0
    for at in range(0, len(g) - 3, 4):
        f = struct.unpack('>f', g[at:at + 4])[0]
        if not (1 / 1048576 < f < 1 / 32): continue
        r = 1 / f; q = 2 ** round(math.log2(r))
        if abs(r / q - 1) > 0.001: continue
        if found and q != found: return 0
        found = q
    return found

def n64_verts(rom, rows, name):
    for l in open(rows):
        if '/%s.bin' % name in l:
            a, s = map(int, l.split(',')[:2]); break
    else:
        return None
    d = zlib.decompress(rom[a:a + s][2:], -15)
    out = []
    for o in range(0, len(d) - 24, 4):   # node: op = low byte of u16@0, data ptr @4 (seg 5)
        op = struct.unpack('>H', d[o:o + 2])[0]
        if op not in (4, 24) or d[o + 4] != 0x05: continue
        rec = struct.unpack('>I', d[o + 4:o + 8])[0] & 0xFFFFFF
        if rec + 0x18 > len(d): continue
        if op == 4:
            vo = struct.unpack('>I', d[rec + 0xC:rec + 0x10])[0]; nv = struct.unpack('>H', d[rec + 0x10:rec + 0x12])[0]
        else:
            vo = struct.unpack('>I', d[rec + 8:rec + 0xC])[0]; nv = struct.unpack('>H', d[rec + 0xC:rec + 0xE])[0]
        if (vo >> 24) != 5: continue
        vo &= 0xFFFFFF
        if not nv or vo + 16 * nv > len(d): continue
        out += [struct.unpack('>hhh', d[vo + 16 * k:vo + 16 * k + 6]) for k in range(nv)]
    return np.array(out, float) if out else None

rom = open(sys.argv[1], 'rb').read()
for name in sys.argv[4:]:
    src, perm, sign, scale, bc, nc = ROWS[name]
    f = os.path.join(sys.argv[3], 'new', src, 'default.bin')
    uvs = shader_uv(Caff(f)) or 1024
    P = xbla_mesh(f, uvscale=uvs, model=True)[0].reshape(-1, 3)
    H = np.stack([(sign[k] * P[:, perm[k]] - bc[k]) * scale + nc[k] for k in range(3)], 1)
    N = n64_verts(rom, sys.argv[2], name)
    print('%s uv=1/%d hd tris=%d' % (name, uvs, len(P) // 3))
    print('  hd  bbox', H.min(0).round(1), H.max(0).round(1))
    if N is not None:
        print('  n64 bbox', N.min(0).round(1), N.max(0).round(1), '(%d verts)' % len(N))
        print('  size ratio hd/n64', ((H.max(0) - H.min(0)) / np.maximum(N.max(0) - N.min(0), 1e-3)).round(3))
        # our own fit (Dab's perm/sign): scale from the extents, centre from the boxes
        B = np.stack([sign[k] * P[:, perm[k]] for k in range(3)], 1)
        ext_b = B.max(0) - B.min(0); ext_n = N.max(0) - N.min(0)
        sc = float(np.median(ext_n / np.maximum(ext_b, 1e-6)))
        bc2 = (B.max(0) + B.min(0)) / 2; nc2 = (N.max(0) + N.min(0)) / 2
        print('  FIT scale %.5f beancentre %s n64centre %s' % (sc, bc2.round(2), nc2.round(2)))
