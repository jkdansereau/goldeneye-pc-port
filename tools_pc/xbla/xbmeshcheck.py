"""Compare port/src/xblamesh.c against mesh.xbla_mesh().
Usage: python xbmeshcheck.py <default.bin> <uvscale> [path-to-xbmeshcheck-exe] [--model [--uv20]]
Builds the exe with gcc (mingw64 on PATH) if not given. Needs numpy."""
import os, subprocess, sys, tempfile
MODEL = '--model' in sys.argv
if MODEL: sys.argv.remove('--model')
UV20 = '--uv20' in sys.argv   # with --model: stride 20 UVs (XBMESH_UV20)
if UV20: sys.argv.remove('--uv20')
import numpy as np
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
sys.path.insert(0, os.path.join(here, 'xbla_rooms'))
import mesh


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    bin_, scale = sys.argv[1], float(sys.argv[2])
    root = os.path.abspath(os.path.join(here, '..', '..'))
    tmp = tempfile.mkdtemp(prefix='xbmc')
    exe = sys.argv[3] if len(sys.argv) > 3 else os.path.join(tmp, 'xbmeshcheck.exe')
    if len(sys.argv) <= 3:
        subprocess.check_call(['gcc', '-O1', '-I' + os.path.join(root, 'port', 'include'), '-o', exe,
                               os.path.join(here, 'xbmeshcheck.c'), os.path.join(root, 'port', 'src', 'xblamesh.c'),
                               os.path.join(root, 'port', 'src', 'xblacaff.c'), '-lz', '-lm'])
    n = int(subprocess.check_output([exe, bin_, repr(scale), tmp] + ([str(2 | (4 if UV20 else 0))] if MODEL else [])).decode().split()[0])
    rd = lambda nm, dt, shp: np.fromfile(os.path.join(tmp, nm), dt).reshape(shp)
    water, blends, draws, atests, masks, drawlist, vbinfo, spheres, bones, pose, skin, posenames = [], [], [], [], [], [], [], [], [], [], [], []
    import x360tex
    from caff import Caff
    glass = [0] * len(list(x360tex.read_textures(Caff(bin_))))
    P, UV, COL, ORD, _ = mesh.xbla_mesh(bin_, draws=draws, uvscale=scale, water=None if MODEL else water, blends=blends, model=MODEL, atests=atests, uv20=UV20, masks=masks, drawlist=drawlist, glass=glass, vbinfo=vbinfo, spheres=spheres, bones=bones, pose=pose, skin=skin, posenames=posenames)
    cat = lambda L: np.concatenate(L) if L else np.zeros(0)
    W, B, D = cat(water).astype(np.uint8), cat(blends).astype(np.uint8), cat(draws).astype(np.uint32)
    A = cat(atests).astype(np.uint16)
    MT = np.concatenate([x[0] for x in masks]).astype(np.int32) if masks else np.zeros(0, np.int32)
    MU = np.concatenate([x[1] for x in masks]) if masks else np.zeros((0, 3, 2))
    MA = np.concatenate([x[2] for x in masks]).astype(np.uint8) if masks else np.zeros((0, 3), np.uint8)
    if MODEL: W = np.zeros(len(P), np.uint8)
    if n != len(P):
        print('COUNT MISMATCH: C %d vs py %d' % (n, len(P)))
        sys.exit(1)
    bad = []
    dp = du = 0
    # D933: Dab's draw list (pc, picture, vertex shader, blend, alpha test), triangles or not
    DL = np.fromfile(os.path.join(tmp, 'drawlist.u32'), '<u4').reshape(-1, 5)
    DLpy = np.array(drawlist, np.int64).reshape(-1, 5).astype(np.uint32)
    if DL.shape != DLpy.shape or not np.array_equal(DL, DLpy): bad.append('drawlist')
    GL = np.fromfile(os.path.join(tmp, 'glass.u8'), np.uint8)
    if not np.array_equal(GL, np.array(glass, np.uint8)): bad.append('glass')
    # D935: per triangle (vertex buffer .gpu offset, three vertex indices)
    VB = np.concatenate([np.fromfile(os.path.join(tmp, 'vbo.u32'), '<u4').reshape(-1, 1),
                         np.fromfile(os.path.join(tmp, 'vi.u32'), '<u4').reshape(-1, 3)], 1).astype(np.int64)
    VBpy = np.concatenate(vbinfo) if vbinfo else np.zeros((0, 4), np.int64)
    if VB.shape != VBpy.shape or not np.array_equal(VB, VBpy): bad.append('vbinfo')
    SP = np.fromfile(os.path.join(tmp, 'sphere.u8'), np.uint8)
    SPpy = np.concatenate(spheres).astype(np.uint8) if spheres else np.zeros(0, np.uint8)
    if not np.array_equal(SP, SPpy): bad.append('sphere')
    BN = np.fromfile(os.path.join(tmp, 'bone.i16'), '<i2').reshape(-1, 3)
    BNpy = np.concatenate(bones).astype(np.int16) if bones else np.zeros((0, 3), np.int16)
    if BN.shape != BNpy.shape or not np.array_equal(BN, BNpy): bad.append('bone')
    BD = np.fromfile(os.path.join(tmp, 'bind.f32'), '<f4').reshape(-1, 3)
    if BD.shape != (len(pose), 3) or (len(pose) and np.abs(BD - np.array(pose, np.float32)).max() > 0): bad.append('pose')
    B4 = np.fromfile(os.path.join(tmp, 'bone4.i16'), '<i2').reshape(-1, 3, 4)
    W4 = np.fromfile(os.path.join(tmp, 'weight4.u8'), np.uint8).reshape(-1, 3, 4)
    B4py = np.concatenate([x[0] for x in skin]).astype(np.int16) if skin else np.zeros((0, 3, 4), np.int16)
    W4py = np.concatenate([x[1] for x in skin]).astype(np.uint8) if skin else np.zeros((0, 3, 4), np.uint8)
    if B4.shape != B4py.shape or not np.array_equal(B4, B4py) or not np.array_equal(W4, W4py): bad.append('skin')
    raw = open(os.path.join(tmp, 'bonenames.c32'), 'rb').read()
    NM = [raw[k:k + 32].split(b'\0')[0].decode('latin1') for k in range(0, len(raw), 32)]
    if NM != posenames: bad.append('posenames')
    if n:
        dp = np.abs(rd('pos.f32', '<f4', (n, 3, 3)) - P).max()
        du = np.abs(rd('uv.f32', '<f4', (n, 3, 2)) - UV).max()
        if dp > 1e-4: bad.append('P')
        if du > 1e-4: bad.append('UV')
        mk = MT >= 0   # mask UV / alpha only mean something where there is a mask
        if mk.any():
            if np.abs(rd('maskuv.f32', '<f4', (n, 3, 2))[mk] - MU[mk]).max() > 1e-4: bad.append('maskuv')
            if not np.array_equal(rd('maskalpha.u8', np.uint8, (n, 3))[mk], MA[mk]): bad.append('maskalpha')
        for nm, dt, shp, ref in (('col.u8', np.uint8, (n, 3, 4), COL), ('tex.i32', '<i4', (n,), ORD),
                                 ('blend.u8', np.uint8, (n,), B), ('draw.u32', '<u4', (n,), D),
                                 ('water.u8', np.uint8, (n,), W), ('atest.u16', '<u2', (n,), A),
                                 ('mask.i32', '<i4', (n,), MT)):
            if not np.array_equal(rd(nm, dt, shp), ref):
                bad.append(nm)
    print('%s: tris=%d maxdP=%g maxdUV=%g water=%d blend=%d atest=%d mask=%d draws=%d vs=%d glass=%d tinted=%d sphere=%d bones=%d boned=%d -> %s' %
          (os.path.basename(os.path.dirname(bin_)), n, dp, du, int(W.sum()), int(B.sum()), int((A != 0).sum()), int((MT >= 0).sum()),
           len(DL), len(set(DL[:, 2].tolist())) if len(DL) else 0, int((GL & 1).sum()), int(((GL & 2) > 0).sum()), int(SP.sum()), len(pose), int((BN >= 0).any(1).sum()),
           'FAIL ' + ','.join(bad) if bad else 'OK'))
    sys.exit(1 if bad else 0)


main()
