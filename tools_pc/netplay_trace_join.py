#!/usr/bin/env python3
"""Join GE_NETTRACE logs from a co-op host and client.

usage: netplay_trace_join.py <hostlog> <clientlog> [--threshold N]

Pairs NETTRACE lines by (wire id, in-stage frame f) and prints, per wire id,
the max/mean xz position gap host-vs-client, plus the frames where the gap
exceeds the threshold (default 100 units). For the client's own player
(wire 1) the baseline gap is ~RTT/2 of travel; a mirror (wire 0) gap is the
client interpolation lag. Also prints the client's own-correction stats
(corr / ncorr) and the host's MOVE gap counters from the last lines.
"""
import math
import re
import sys

def parse(path, side):
    out = {}
    last = {}
    pat = re.compile(r'NETTRACE side=%s ' % side)
    with open(path, errors='replace') as f:
        for line in f:
            if not pat.search(line):
                continue
            kv = dict(re.findall(r'(\w+)=(\S+)', line))
            try:
                w = int(kv['wire']); fr = int(kv['f'])
                pos = tuple(float(x) for x in kv['pos'].split(','))
            except (KeyError, ValueError):
                continue
            out[(w, fr)] = (pos, kv)
            last[w] = kv
    return out, last

def main():
    a = sys.argv[1:]
    thr = 100.0
    if '--threshold' in a:
        i = a.index('--threshold'); thr = float(a[i + 1]); del a[i:i + 2]
    if len(a) != 2:
        print(__doc__); return 2
    host, hlast = parse(a[0], 'H')
    cli, clast = parse(a[1], 'C')
    keys = sorted(set(host) & set(cli))
    print("paired samples: %d (host %d, client %d)" % (len(keys), len(host), len(cli)))
    for w in sorted({k[0] for k in keys}):
        gaps = []
        bad = []
        for (ww, fr) in keys:
            if ww != w:
                continue
            hp = host[(ww, fr)][0]; cp = cli[(ww, fr)][0]
            g = math.hypot(hp[0] - cp[0], hp[2] - cp[2])
            gaps.append(g)
            if g > thr:
                bad.append((fr, g))
        who = 'host' if w == 0 else 'client'
        print("wire %d (%s's player): n=%d max_gap=%.1f mean_gap=%.1f frames>%g: %d"
              % (w, who, len(gaps), max(gaps), sum(gaps) / len(gaps), thr, len(bad)))
        if bad:
            print("  gap>thr at f=" + ", ".join("%d(%.0f)" % b for b in bad[:20]) +
                  (" ..." if len(bad) > 20 else ""))
    # the client's own-player (wire 1) per-frame correction after the
    # stage-start settle window (f >= 100): nonzero corr = the server
    # moved the client's own body (the lerp tug-of-war, or a snap)
    corr = [float(kv['corr']) for (w, fr), (_, kv) in sorted(cli.items())
            if w == 1 and fr >= 100 and 'corr' in kv]
    if corr:
        nz = [c for c in corr if c > 0.01]
        print("client own-player corrections (f>=100): %d of %d samples nonzero, "
              "mean(nonzero)=%.2f max=%.2f, snaps(>100)=%d" %
              (len(nz), len(corr), (sum(nz) / len(nz)) if nz else 0.0,
               max(corr), len([c for c in nz if c > 100])))
    for w, kv in sorted(clast.items()):
        if 'ncorr' in kv:
            print("client wire %d last: ncorr=%s corr=%s gap=%s" % (w, kv['ncorr'], kv['corr'], kv['gap']))
            break
    for w, kv in sorted(hlast.items()):
        if 'seqgaps' in kv:
            print("host last: moverx=%s seqgaps=%s rejects=%s maxspd=%s" %
                  (kv['moverx'], kv['seqgaps'], kv['rejects'], kv['maxspd']))
            break
    return 0

if __name__ == '__main__':
    sys.exit(main())
