"""Levels census pass: per-level UV scale + stream stride stats over a dump."""
import collections, csv, os, struct, sys
import xbla_spatial as xs
from caff import Caff
from .seg import UV_TABLE, level_uv_scale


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
