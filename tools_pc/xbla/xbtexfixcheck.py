"""Compare port/src/xblatexfix.c (Dab's beanBleedCutout + beanKeyStencil)
byte for byte against xbla_rooms/texfix.py on every picture of the XBLA prop
models in port/src/xblaproptable.h (both fixes run on every picture, ungated:
this tests the functions, not Dab's blended-only gate).
Usage: python xbtexfixcheck.py <xbla files dir> [path-to-exe]
Builds the exe with gcc (mingw64 on PATH) if not given."""
import os, re, subprocess, sys, tempfile
import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
import x360tex
from caff import Caff
from xbla_rooms import texfix

root = os.path.join(here, '..', '..')
files = sys.argv[1]
exe = sys.argv[2] if len(sys.argv) > 2 else None
if not exe:
    exe = os.path.join(tempfile.mkdtemp(), 'xbtexfixcheck.exe')
    subprocess.check_call(['gcc', '-O1', '-I' + os.path.join(root, 'port', 'include'), '-o', exe,
                           os.path.join(here, 'xbtexfixcheck.c'), os.path.join(root, 'port', 'src', 'xblatexfix.c')])

srcs = []
for l in open(os.path.join(root, 'port', 'src', 'xblaproptable.h')):
    m = re.match(r'\s*XBPROPROW\("\w+", "([^"]+)"', l)
    if m and m.group(1) not in srcs:
        srcs.append(m.group(1))

imgs, want = [], []
for s in srcs:
    f = os.path.join(files, 'new', s, 'default.bin')
    if not os.path.exists(f):
        continue
    for t in x360tex.read_textures(Caff(f)):
        if t['gpu'] is None:
            continue
        img = x360tex.decode(t['gpu'], t['fmt'], t['w'], t['h'], t['swap'], t['mips'])
        if img.shape[2] == 3:
            img = np.dstack([img, np.full(img.shape[:2], 255, np.uint8)])
        img = np.ascontiguousarray(img)
        imgs.append((s, t['name'], img.copy()))
        bled = texfix.bleed_cutout(img)
        keyed = texfix.key_stencil(img)
        want.append((bled, keyed, img))

inp = b''.join(b'%d %d\n' % (im.shape[1], im.shape[0]) + im.tobytes() for _, _, im in imgs)
out = subprocess.run([exe], input=inp, stdout=subprocess.PIPE, check=True).stdout
at, bad, nbled, nkeyed = 0, 0, 0, 0
for (s, nm, im), (bled, keyed, ref) in zip(imgs, want):
    nl = out.index(b'\n', at)
    ck = int(out[at:nl]); at = nl + 1
    n = im.size
    got = np.frombuffer(out[at:at + n], np.uint8).reshape(im.shape); at += n
    nbled += bled; nkeyed += keyed
    if ck != keyed or not np.array_equal(got, ref):
        bad += 1
        print('MISMATCH', s, nm, 'keyed c=%d py=%d' % (ck, keyed), 'bytes differ', int((got != ref).sum()))
print('%d pictures from %d models: %d bled, %d keyed, %d mismatches' % (len(imgs), len(srcs), nbled, nkeyed, bad))
sys.exit(1 if bad else 0)
