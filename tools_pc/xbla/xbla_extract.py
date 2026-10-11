#!/usr/bin/env python3
"""Bulk-decode XBLA ('Bean') CAFF textures to a cache dir (outside the repo).

usage: xbla_extract.py --dump <Bean/files> --out <cache> [--sets original new] [--jobs N]
Writes <out>/<set>/<relpath with _>__<ord>_<hash>.png and <out>/index.csv.
Normal/spec maps (non-colour formats, or bluish low-variance stats) are flagged, not written.
"""
import argparse, csv, os, sys
from collections import Counter
from multiprocessing import Pool
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from caff import Caff
import x360tex


def is_normalish(im):
    rgb = im[..., :3].reshape(-1, 3).astype(np.float32)
    m = rgb.mean(0)
    return bool(abs(m[0] - 128) < 28 and abs(m[1] - 128) < 28 and m[2] > 200 and rgb[:, 2].std() < 30)


def job(args):
    dump, out, st, path = args
    rel = os.path.relpath(os.path.dirname(path), os.path.join(dump, st)).replace('\\', '/')
    tag = rel.replace('/', '_')
    rows = []
    try:
        c = Caff(path)
        tl = list(x360tex.read_textures(c))
    except Exception as e:
        return [(st, rel, -1, '', 0, 0, 0, 0, 'caff_error', -1)]
    os.makedirs(os.path.join(out, st), exist_ok=True)
    for n, t in enumerate(tl):
        key = t['name'].split('.')[0]
        fn = '%s__%02d_%s.png' % (tag, n, key)
        status = 'ok'
        if t['gpu'] is None:
            status = 'nogpu'
        elif t['fmt'] not in (6, 0x12, 0x13, 0x14):
            status = 'fmt%02x' % t['fmt']
        else:
            try:
                im = x360tex.decode(t['gpu'], t['fmt'], t['w'], t['h'], t['swap'], t['mips'])
                if is_normalish(im):
                    status = 'normal'
                else:
                    Image.fromarray(im).save(os.path.join(out, st, fn))
            except Exception:
                status = 'err'
        rows.append((st, rel, n, key, t['w'], t['h'], t['fmt'], t['mips'], status, t['index']))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dump', required=True, help='Bean/files directory of the XBLA dump')
    ap.add_argument('--out', required=True, help='cache directory (outside the repo)')
    ap.add_argument('--sets', nargs='+', default=['original', 'new'])
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 2)
    a = ap.parse_args()
    tasks = []
    for st in a.sets:
        for dp, _, fs in os.walk(os.path.join(a.dump, st)):
            if dp.endswith('_hits'):
                continue
            for f in fs:
                if f == 'default.bin':
                    tasks.append((a.dump, a.out, st, os.path.join(dp, f)))
    os.makedirs(a.out, exist_ok=True)
    allrows = []
    with Pool(a.jobs) as p:
        for r in p.imap_unordered(job, tasks, chunksize=4):
            allrows += r
    allrows.sort(key=lambda r: (r[0], r[1], r[2]))
    with open(os.path.join(a.out, 'index.csv'), 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow('set rel ord hash w h fmt mips status caffidx'.split())
        w.writerows(allrows)
    print(Counter((r[0], r[8]) for r in allrows))


if __name__ == '__main__':
    main()
