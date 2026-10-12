"""Host check for port/src/xblalevel.c (step 6a): xblevelcheck.c runs Dab's
build() passes (takeBackdrop, deal + far-triangle move, hidden rooms) over
the XBLA mesh with the N64 file-rooms of --pccg's bg seg; the checks here
compare them against numpy (backdrop pictures vs xbla_rooms/backdrop.py,
the deal vs a brute-force nearest-file-triangle over every room, the
Vtx-reach fit, conservation).
Usage: python xblevelcheck.py --pccg <pccg-dir> --mesh <default.bin>
        --uvscale N [--seg NAME] [--assign NPZ] [exe].
Builds the exe with gcc (mingw64 on PATH) unless one is given as the last
arg.  Needs numpy + the xbla_rooms modules (this dir)."""
import argparse, os, re, subprocess, sys, tempfile

import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, '..', '..'))
sys.path.insert(0, here)
sys.path.insert(0, os.path.join(here, 'xbla_rooms'))
import backdrop
from mesh import xbla_mesh
from seg import Seg, read_manifest, room_n64

ASSIGN_CELL = 64.0    # Dab ASSIGN_CELL, gebeanstage.c:50: the deal's gate, one cell


def dab_point_tri_d2(q, A):
    """(q (M,3), A (N,3,3), float64) -> (M,N): squared distance of q to each
    triangle.  Dab's pointTriDist() (gebeanstage.c:266, Ericson's six-region
    form) vectorised over the triangles; the region masks are his branch
    order."""
    a, b, c = A[:, 0], A[:, 1], A[:, 2]
    ab, ac = b - a, c - a
    d1 = (ab[None] * (q[:, None] - a[None])).sum(2)
    d2 = (ac[None] * (q[:, None] - a[None])).sum(2)
    m = (d1 <= 0) & (d2 <= 0)
    qn = np.where(m[..., None], a[None], np.zeros_like(q[:, None, :]))
    bp = q[:, None] - b[None]
    d3 = (ab[None] * bp).sum(2)
    d4 = (ac[None] * bp).sum(2)
    m2 = (~m) & (d3 >= 0) & (d4 <= d3)
    qn = np.where(m2[..., None], b[None], qn); m |= m2
    vc = d1 * d4 - d3 * d2
    m3 = (~m) & (vc <= 0) & (d1 >= 0) & (d3 <= 0)
    with np.errstate(invalid='ignore', divide='ignore'):
        v = d1 / np.where(d1 - d3 == 0, 1e-30, d1 - d3)
    qn = np.where(m3[..., None], a[None] + ab[None] * v[:, :, None], qn); m |= m3
    cp = q[:, None] - c[None]
    d5 = (ab[None] * cp).sum(2)
    d6 = (ac[None] * cp).sum(2)
    m4 = (~m) & (d6 >= 0) & (d5 <= d6)
    qn = np.where(m4[..., None], c[None], qn); m |= m4
    vb = d5 * d2 - d1 * d6
    m5 = (~m) & (vb <= 0) & (d2 >= 0) & (d6 <= 0)
    with np.errstate(invalid='ignore', divide='ignore'):
        w = d2 / np.where(d2 - d6 == 0, 1e-30, d2 - d6)
    qn = np.where(m5[..., None], a[None] + ac[None] * w[:, :, None], qn); m |= m5
    va = d3 * d6 - d5 * d4
    m6 = (~m) & (va <= 0) & (d4 - d3 >= 0) & (d5 - d6 >= 0)
    with np.errstate(invalid='ignore', divide='ignore'):
        w6 = (d4 - d3) / np.where((d4 - d3) + (d5 - d6) == 0, 1e-30, (d4 - d3) + (d5 - d6))
    qn = np.where(m6[..., None], b[None] + (c - b)[None] * w6[:, :, None], qn); m |= m6
    s = va + vb + vc
    with np.errstate(invalid='ignore', divide='ignore'):
        vv = vb / np.where(s == 0, 1e-30, s)
        ww = vc / np.where(s == 0, 1e-30, s)
    qn = np.where(~m[..., None], a[None] + ab[None] * vv[:, :, None] + ac[None] * ww[:, :, None], qn)
    e = q[:, None] - qn
    return (e * e).sum(2)


def write_rooms_bin(path, seg, rooms):
    """nrooms i32, then nrooms*3 f32 positions, then a triangle count i32,
    then per triangle room i32 + 9 f32 (xblevelcheck.c)."""
    nrooms = len(seg.rooms)
    ntris = sum(len(r['T']) for r in rooms.values())
    with open(path, 'wb') as f:
        np.array([nrooms], np.int32).tofile(f)
        np.array([seg.rooms[i][3] for i in range(nrooms)], np.float32).tofile(f)
        np.array([ntris], np.int32).tofile(f)
        for i in sorted(rooms):
            T = rooms[i]['T']
            if len(T):
                # one 10-word record per triangle: room i32 + 9 f32 (the
                # C reads them in this order)
                buf = np.empty(len(T) * 10, np.int32)
                buf[0::10] = i
                Ti = T.astype(np.float32).view(np.int32).reshape(len(T), 9)
                for k in range(9):
                    buf[1 + k::10] = Ti[:, k]
                buf.tofile(f)
    return nrooms, ntris


def build_exe(exe, inc, srcs):
    """Compile the oracle exe.  Tries each gcc on PATH by full path, each
    with its own directory prepended to the child's PATH: a relocated msys2
    tree's gcc finds cc1's DLLs only when its bin dir leads PATH, and a
    bare 'gcc' can be unfindable by CreateProcess in an agent shell's
    converted environment."""
    import shutil
    cands = [g for g in (shutil.which('gcc'),)
             if g] + [os.path.join(p, 'gcc.exe')
                       for p in os.environ['PATH'].split(os.pathsep)
                       if os.path.isfile(os.path.join(p, 'gcc.exe'))]
    seen, uniq = set(), []
    for g in cands:
        if g and g not in seen:
            seen.add(g); uniq.append(g)
    if not uniq:
        uniq = ['gcc']    # let the shell's PATH search decide
    err = None
    for g in uniq:
        env = dict(os.environ)
        if os.path.dirname(g):
            env['PATH'] = os.path.dirname(g) + os.pathsep + env['PATH']
        env.setdefault('PATHEXT', '.COM;.EXE;.BAT;.CMD')
        r = subprocess.run([g, '-O1', '-I', inc, '-o', exe] + srcs + ['-lz', '-lm'],
                           capture_output=True, text=True, env=env)
        if r.returncode == 0:
            return os.path.dirname(g)
        err = (g, (r.stderr or r.stdout)[-400:])
    raise RuntimeError('gcc build failed with %s:\n%s' % ((err or ('gcc', 'no gcc found on PATH'))))


def main():
    a = argparse.ArgumentParser(description=__doc__)
    a.add_argument('--pccg', required=True, help='pccg dir (manifest.csv + pccg.bin)')
    a.add_argument('--mesh', required=True, help='XBLA level default.bin')
    a.add_argument('--uvscale', type=float, required=True)
    a.add_argument('--scale', type=float, default=1.0,
                   help="the level row's Bean -> bg units (xblalevelgame.c s_rows; Dam 1, Facility 0.6410249)")
    a.add_argument('--seg', default='bg/bg_dam_all_p.seg', help='the bg seg name in the manifest')
    a.add_argument('--assign', default=None, help='offline analyze .npz (key room): informational')
    args, rest = a.parse_known_args()
    exe = rest[0] if rest else None

    man = read_manifest(os.path.join(args.pccg, 'manifest.csv'))
    big = open(os.path.join(args.pccg, 'pccg.bin'), 'rb').read()
    off, size = man[args.seg]
    seg = Seg(big[off:off + size])
    rooms = room_n64(seg)
    allT = np.concatenate([rooms[i]['T'] for i in sorted(rooms)], axis=0)
    FR = np.concatenate([np.full(len(rooms[i]['T']), i, np.int64) for i in sorted(rooms)])
    pos32 = np.array([seg.rooms[i][3] for i in range(len(seg.rooms))], np.float32)

    tmp = tempfile.mkdtemp(prefix='xbxlv')
    if exe is None:
        exe = os.path.join(tmp, 'xblevelcheck.exe')
        gcc_dir = build_exe(exe, os.path.join(root, 'port', 'include'),
                            [os.path.join(here, 'xblevelcheck.c'), os.path.join(root, 'port', 'src', 'xblalevel.c'),
                             os.path.join(root, 'port', 'src', 'xblamat.c'),
                             os.path.join(root, 'port', 'src', 'xblamesh.c'),
                             os.path.join(root, 'port', 'src', 'xblacaff.c')])
        run_env = dict(os.environ, PATH=gcc_dir + os.pathsep + os.environ['PATH'])
    else:
        run_env = None
    rooms_bin = os.path.join(tmp, 'rooms.bin')
    write_rooms_bin(rooms_bin, seg, rooms)
    out = subprocess.run([exe, args.mesh, repr(args.uvscale), rooms_bin, tmp, repr(args.scale)],
                         capture_output=True, text=True, env=run_env)
    if out.returncode:
        raise SystemExit('xblevelcheck.exe failed (rc %d) [exe %s, rooms %s]:\n%s\n%s' %
                         (out.returncode, exe, rooms_bin, out.stdout, out.stderr))
    out = out.stdout
    counts = dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', out.splitlines()[0]))

    # one rendergraph walk both sides share (water included, as the C's
    # XBMESH_WATER walk)
    P, UV, COL, ORD = xbla_mesh(args.mesh, uvscale=args.uvscale, water=[])[:4]
    # the row scale, in float32 as the C applies it
    P = (P.astype(np.float32) * np.float32(args.scale)).astype(P.dtype)
    n = len(P)
    Croom = np.fromfile(os.path.join(tmp, 'room.u16'), np.uint16).astype(np.int64)
    Cpre = np.fromfile(os.path.join(tmp, 'room_dealt.u16'), np.uint16).astype(np.int64)
    btex = np.fromfile(os.path.join(tmp, 'backdrop_tex.i16'), np.int16)
    hid = np.fromfile(os.path.join(tmp, 'hidden.u8'), np.uint8)
    taken = counts['taken']
    kept = n - taken

    bad = []

    # 1. Backdrop: the pictures xblvTakeBackdrop took == classify's ordinals,
    #    over the X/Z extent of every file triangle (emit.py's cmd_analyze)
    mn = (float(allT[:, :, 0].min()), float(allT[:, :, 2].min()))
    mx = (float(allT[:, :, 0].max()), float(allT[:, :, 2].max()))
    bdmask, binfo = backdrop.classify(P, ORD, mn, mx)
    py_ords = set(binfo)
    c_ords = set(int(t) for t in btex[:taken])
    ok1 = c_ords == py_ords
    print('backdrop: C ordinals %s == classify %s -> %s' % (sorted(c_ords), sorted(py_ords), 'PASS' if ok1 else 'FAIL'))
    if not ok1:
        bad.append('backdrop ordinals')

    # the remaining triangles, in the C's compacted order (its take set)
    rem = np.nonzero(~np.isin(ORD, sorted(c_ords)))[0]
    if len(rem) != kept:
        print('remaining count %d != C kept %d -> FAIL' % (len(rem), kept))
        bad.append('remaining count')
        rem = rem[:kept]

    # 2. Deal vs brute force: the seeded sample's triangle middles to EVERY
    #    file triangle (Dab's pointTriDist vectorised); where the global
    #    nearest is within one cell, the C's room's nearest file triangle
    #    must be at the same squared distance (a mismatch is allowed only
    #    on an exact tie of the brute argmin; moved triangles skip)
    P32 = P.astype(np.float32)
    cand = np.nonzero(Croom > 0)[0]
    rng = np.random.default_rng(0)
    samp = np.sort(rng.choice(cand, min(3000, len(cand)), replace=False)) if len(cand) else np.zeros(0, np.int64)
    qf = ((P32[rem[samp], 0] + P32[rem[samp], 1] + P32[rem[samp], 2]) / 3.0).astype(np.float64)
    gmin, droom, croomd = np.zeros(len(samp)), np.zeros(len(samp)), np.zeros(len(samp))
    for lo in range(0, len(samp), 256):
        hi = min(lo + 256, len(samp))
        D2 = dab_point_tri_d2(qf[lo:hi], allT)
        am = D2.argmin(1)
        gmin[lo:hi] = D2[np.arange(hi - lo), am]
        eq = (FR[None, :] == Croom[samp[lo:hi]][:, None])
        croomd[lo:hi] = np.where(eq, D2, np.inf).min(1)
        droom[lo:hi] = FR[am]
    moved = Cpre != Croom
    msamp = moved[samp]
    gate = np.sqrt(gmin) <= ASSIGN_CELL
    tol = 1e-3 * np.maximum(1.0, gmin)
    check = gate & ~msamp
    agree = check & (np.abs(croomd - gmin) <= tol)
    ncheck = int(check.sum())
    rate = 100.0 * int(agree.sum()) / ncheck if ncheck else 100.0
    ce = [(int(rem[s]), int(Croom[s]), int(droom[lo]), float(croomd[lo]), float(gmin[lo]))
          for lo, s in enumerate(samp) if check[lo] and not agree[lo]]
    ok2 = not ce
    print('deal vs brute: %d/%d gated agree (%.1f%%, %d moved skipped, %d global-nearest > 1 cell)'
          % (int(agree.sum()), ncheck, rate, int(msamp.sum()), int((~gate).sum())))
    for s, cr, br, dc, dg in ce[:5]:
        print('  counterexample tri %d: C room %d (d2 %.2f) vs brute room %d (d2 %.2f)' % (s, cr, dc, br, dg))
    if not ok2:
        bad.append('deal %d counterexamples' % len(ce))

    # 3. Fits: every dealt triangle's corners within s16 of its room's
    #    position, C's roundf (away from zero)
    sel = np.nonzero(Croom > 0)[0]
    D = P32[rem[sel]] - pos32[Croom[sel]][:, None, :]
    R = np.where(D >= 0, np.floor(D + 0.5), np.ceil(D - 0.5))
    off = np.nonzero((R < -32768) | (R > 32767))[0]
    ok3 = not len(off)
    print('fits: %d of %d dealt tris within s16 of their room -> %s' % (len(sel) - len(off), len(sel), 'PASS' if ok3 else 'FAIL'))
    if not ok3:
        bad.append('fits %d' % len(off))

    # 4. Conservation: dealt + farOff + taken == tris in
    dealt = int((Croom > 0).sum())
    ok4 = dealt + counts['faroff'] + taken == n
    print('conservation: dealt %d + faroff %d + taken %d == tris in %d -> %s' %
          (dealt, counts['faroff'], taken, n, 'PASS' if ok4 else 'FAIL'))
    if not ok4:
        bad.append('conservation')

    # 5. Informational: share of the C's rooms equal to the offline analyze
    if args.assign:
        zr = np.load(args.assign)
        share = 100.0 * float((Croom == zr['room'][rem].astype(np.int64)).mean()) if kept else 0.0
        print('assign (informational): %s of dealt C rooms == offline analyze room' % ('%.1f%%' % share if kept else 'n/a'))

    print('hidden: %d rooms of %d (C); classify backdrop tris: %d' %
          (int(hid.sum()), len(hid), int(bdmask.sum())))
    if bad:
        print('FAIL: %s' % '; '.join(bad))
        sys.exit(1)
    print('ALL PASS')


if __name__ == '__main__':
    main()
