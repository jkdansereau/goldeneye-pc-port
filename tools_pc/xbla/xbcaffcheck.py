"""Compare port/src/xblacaff.c against caff.py + x360tex.py, byte for byte.
Usage: python xbcaffcheck.py <default.bin> [path-to-xbcaffcheck-exe]
Builds the exe with gcc (mingw64 on PATH) if not given."""
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
from caff import Caff
import x360tex

def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    bin_, root = sys.argv[1], os.path.abspath(os.path.join(here, '..', '..'))
    tmp = tempfile.mkdtemp(prefix='xbcc')
    exe = sys.argv[2] if len(sys.argv) > 2 else os.path.join(tmp, 'xbcaffcheck.exe')
    if len(sys.argv) <= 2:
        subprocess.check_call(['gcc', '-O1', '-I' + os.path.join(root, 'port', 'include'), '-o', exe,
                               os.path.join(here, 'xbcaffcheck.c'), os.path.join(root, 'port', 'src', 'xblacaff.c'), '-lz'])
    out = subprocess.check_output([exe, bin_, tmp]).decode().splitlines()
    c = Caff(bin_)
    ref = list(x360tex.read_textures(c))
    ok, bad, skip = 0, [], 0
    if len(out) != len(ref):
        print('COUNT MISMATCH: C %d vs py %d' % (len(out), len(ref)))
    for line, t in zip(out, ref):
        f = line.split()
        idx, w, h, fmt, sw, mips, gl = map(int, f[:7])
        if (idx, w, h, fmt, sw, mips) != (t['index'], t['w'], t['h'], t['fmt'], t['swap'], t['mips']):
            bad.append((idx, 'header', fmt)); continue
        if t['gpu'] is None:
            if f[7] != 'nogpu': bad.append((idx, 'gpu-presence', fmt))
            else: skip += 1
            continue
        if gl != len(t['gpu']): bad.append((idx, 'gpulen', fmt)); continue
        p = os.path.join(tmp, '%d.rgba' % idx)
        got = open(p, 'rb').read() if os.path.exists(p) else None
        try:
            exp = x360tex.decode(t['gpu'], t['fmt'], t['w'], t['h'], t['swap'], t['mips']).tobytes()
        except NotImplementedError:
            exp = None
        if got == exp: ok += 1
        else: bad.append((idx, 'pixels', hex(fmt)))
    print('textures %d: identical %d, no-gpu %d, differ %d' % (len(ref), ok, skip, len(bad)))
    for b in bad: print('  DIFF', b)
    sys.exit(1 if bad or len(out) != len(ref) else 0)
main()
