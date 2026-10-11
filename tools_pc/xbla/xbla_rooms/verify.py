"""Verify pass: the offline gate every emit is checked against."""
import collections, re, sys
import numpy as np
from .seg import common, inflate, room_n64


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
    # D909: the every-room gate marker (tools_pc/xbla/xbla_rooms/emit.py, XRM1)
    # must be present - without it the PC port runs the stock N64 path.
    import struct as st
    xrm = [k for k in man if k.startswith('xbla-rooms-')]
    for k in xrm:
        off, sz = man[k]
        magic, stage, roomcount, meshdiag = st.unpack_from('<4sIIf', big, off)
        print('%s: magic %s stage %d rooms %d meshdiag %.0f' % (k, magic, stage, roomcount, meshdiag))
    bad = tot['dropped'] > 0 or size / 1e6 > a.budget or not xrm
    print('VERIFY', 'FAIL' if bad else 'PASS')
    sys.exit(1 if bad else 0)
