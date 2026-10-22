#!/usr/bin/env python3
"""Evaluate one stage of the co-op all-stage matrix (D1070).

usage: netplay_stage_eval.py <stage> <name> <hostlog> <clientlog> <rcH> <rcC> [--gap N]

Reads the GE_NETTRACE / NETVIS lines of both sides and prints
  STAGE <id> <name> visible=H/C agree=<maxgapW0>/<maxgapW1> rejects=<n> rc=<H>/<C> <PASS|FAIL reasons>

Pairing: if both logs have >=5 NETPAIR keys (wire, hseq) in common, the
agreement gap is computed on (wire, hseq) pairs using the host's f for the
exclusion window; otherwise falls back to (wire, f) NETTRACE pairing.

visible = <frames the remote body was DRAWN by the local view (ONSCREEN, the
renderer's own flag)>:<frames sampled>, over the adjacent+facing window when
GE_NETVISWARP is on; a side with bodyok < frames is a
registration failure and always FAIL. Exit 0 = PASS.
"""
import math, re, sys

def kvs(line):
    return dict(re.findall(r'(\w+)=(\S+)', line))

def load(path):
    tr, vis, last_h, np_ = {}, [], None, {}
    for line in open(path, errors='replace'):
        if 'NETTRACE side=' in line:
            k = kvs(line)
            try:
                tr[(int(k['wire']), int(k['f']))] = tuple(float(x) for x in k['pos'].split(','))
            except (KeyError, ValueError):
                continue
            if 'rejects' in k:
                last_h = k
        elif 'NETPAIR side=' in line:
            k = kvs(line)
            try:
                np_[(int(k['wire']), int(k['hseq']))] = (tuple(float(x) for x in k['pos'].split(',')), int(k['f']))
            except (KeyError, ValueError):
                continue
        elif 'NETVIS side=' in line:
            vis.append(kvs(line))
    return tr, vis, last_h, np_

def main():
    a = sys.argv[1:]
    gap_lim = 100.0
    if '--gap' in a:
        i = a.index('--gap'); gap_lim = float(a[i + 1]); del a[i:i + 2]
    sid, name, hl, cl, rch, rcc = a[:6]
    ht, hv, hlast, hnp = load(hl)
    ct, cv, _, cnp = load(cl)
    why = []
    vis = []
    for side, v in (('H', hv), ('C', cv)):
        if not v:
            vis.append('none'); why.append('no NETVIS lines (%s never in a live 2P stage)' % side)
            continue
        z = v[-1]
        fr, on, ok = int(z['frames']), int(z['on']), int(z['bodyok'])
        fn, fo = int(z.get('facen', 0)), int(z.get('faceon', 0))
        if z.get('warp') == '1':
            vis.append('%d:%d' % (fo, fn))          # drawn:frames in the face window
            if fn < 100:
                why.append('%s face window only %d frames (warp failed?)' % (side, fn))
            elif fo < fn * 0.2:
                why.append('%s remote body drawn only %d/%d frames while adjacent and faced (pitch swept; why=%s aimcos=%s)' % (side, fo, fn, z.get('why'), z.get('aimcos')))
        else:
            vis.append('%d:%d' % (on, fr))
        if fr < 300:
            why.append('%s only %d render frames' % (side, fr))
        if ok < fr * 0.98:
            why.append('%s remote body not registered (bodyok %d/%d rflags=%s rrm=%s)' % (side, ok, fr, z['rflags'], z['rrm']))
        if on == 0 and z.get('warp') != '1':
            why.append('%s remote body never drawn (mind=%s)' % (side, z['mind']))
    # Decide pairing mode
    np_common = set(hnp) & set(cnp)
    use_hseq = len(np_common) >= 5
    pair_tag = 'hseq' if use_hseq else 'f'
    gaps = {}
    if use_hseq:
        keys = sorted(np_common)
        for w in (0, 1):
            g = []
            for k in keys:
                if k[0] != w:
                    continue
                hf = hnp[k][1]  # host's own frame counter for exclusion
                if hf < 100 or (200 <= hf < 700):
                    continue
                g.append(math.hypot(hnp[k][0][0] - cnp[k][0][0], hnp[k][0][2] - cnp[k][0][2]))
            gaps[w] = max(g) if g else -1
            if not g:
                why.append('no paired samples for wire %d' % w)
            elif gaps[w] > gap_lim:
                why.append('wire %d gap %.0f > %.0f' % (w, gaps[w], gap_lim))
    else:
        keys = sorted(set(ht) & set(ct))
        for w in (0, 1):
            g = [math.hypot(ht[k][0] - ct[k][0], ht[k][2] - ct[k][2]) for k in keys if k[0] == w and k[1] >= 100 and not (200 <= k[1] < 700)]
            gaps[w] = max(g) if g else -1
            if not g:
                why.append('no paired samples for wire %d' % w)
            elif gaps[w] > gap_lim:
                why.append('wire %d gap %.0f > %.0f' % (w, gaps[w], gap_lim))
    rej = int(hlast['rejects']) if hlast else -1
    if rej != 0:
        why.append('host rejects=%d' % rej)
    if rch != '0' or rcc != '0':
        why.append('rc H=%s C=%s' % (rch, rcc))
    print('STAGE %s %s visible=%s agree=%.0f/%.0f rejects=%d rc=%s/%s pair=%s %s%s' % (
        sid, name, '/'.join(vis), gaps[0], gaps[1], rej, rch, rcc, pair_tag,
        'PASS' if not why else 'FAIL', ('  [' + '; '.join(why) + ']') if why else ''))
    sys.exit(0 if not why else 1)

main()
