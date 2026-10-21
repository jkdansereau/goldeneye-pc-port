"""Mesh/UV split pass: XBLA rendergraph walk (vertices, UVs, colours, texture
ordinals incl. stride-36 water) and recursive s/t span splitting."""
import struct
import numpy as np
import x360tex
import xbla_spatial as xs
from caff import Caff


# Dab gebean.c beanTexIsGlassOverlay / beanTexSphereMap asset names
_GLASS = {"_0x059B9F65.tga.bin", "_0x00B5FD45.bin", "_0x00B5FD45.bmp.bin",
          "_0x03B30B95.tga.bin", "_0x018952E5.tga.bin", "_0x0F0BCEB5.tga.bin"}
_SPHERE = {"_0x0E1C2BF5.tga.bin", "_0x081346B5.tga.bin", "_0x0B9D6195.tga.bin",
           "_0x0C2BCE25.tga.bin", "_0x018248E5.tga.bin"}
_GESAMP = (0, 0, 1, 2)


def material_texture(vals, cnt, st, pc, tarea, tname):
    """Port of Dab gebean.c beanMaterialTexture(): the largest-area entry, ties to the
    last, glass-overlay / sphere-map entries only when alone; the GoldenEye 4-entry
    shape (slots 0..3, samplers 0,0,1,>=2) takes entry 3. Returns -1 for none."""
    ntex = len(tarea)
    area = lambda t: tarea[t] if 0 <= t < ntex else 0
    nm = lambda t: tname[t] if 0 <= t < ntex else ''
    best = 0; bestarea = 0; found = False; geshape = cnt == 4; v4 = [0] * 4
    for k in range(cnt):
        t = struct.unpack('>I', st[pc + 12 + 8 * k:pc + 16 + 8 * k])[0]
        where = struct.unpack('>I', st[pc + 16 + 8 * k:pc + 20 + 8 * k])[0]
        a = area(t)
        if k < 4:
            v4[k] = t
            if (where >> 16) != k or ((where & 0xffff) != _GESAMP[k] if k < 3 else (where & 0xffff) < _GESAMP[k]):
                geshape = False
        if found and nm(t) in _GLASS: continue
        if found and nm(best) in _GLASS: best, bestarea = t, a; continue
        if found and nm(t) in _SPHERE: continue
        if found and nm(best) in _SPHERE: best, bestarea = t, a; continue
        if not found or a >= bestarea: found, best, bestarea = True, t, a
    if geshape and cnt == 4 and v4[3] < ntex: return v4[3]
    return best if found else 0


def _sphere_frame(raw, tri):
    """D936, Dab gebean.c beanSphereFrame (:6418), f32 as his C, over every
    vertex of the draw's triangles (raw = the buffer's records)."""
    f32 = np.float32
    nv = len(raw)
    n = [f32(0)] * 3; lo = [f32(1e30)] * 3; hi = [f32(-1e30)] * 3
    up = [f32(0), f32(1), f32(0)]; ref = [f32(0)] * 3; count = 0
    for vi in tri.reshape(-1).tolist():
        if vi >= nv: continue
        p, nr = _sphere_vtx(raw[vi])
        if count == 0: ref = list(nr)
        side = f32(-1) if f32(f32(nr[0] * ref[0] + nr[1] * ref[1]) + nr[2] * ref[2]) < 0 else f32(1)
        for k in range(3):
            n[k] = f32(n[k] + f32(nr[k] * side))
            lo[k] = p[k] if p[k] < lo[k] else lo[k]
            hi[k] = p[k] if p[k] > hi[k] else hi[k]
        count += 1
    ln = f32(np.sqrt(f32(f32(f32(n[0] * n[0]) + f32(n[1] * n[1])) + f32(n[2] * n[2]))))
    spread = f32(0.2)
    if count == 0 or ln < f32(0.5) * f32(count):
        n = [f32(0), f32(0), f32(1)]; spread = f32(0)
    else:
        n = [f32(x / ln) for x in n]
    if abs(n[1]) > f32(0.9): up = [f32(0), f32(0), f32(1)]
    t = [f32(up[1] * n[2] - up[2] * n[1]), f32(up[2] * n[0] - up[0] * n[2]), f32(up[0] * n[1] - up[1] * n[0])]
    ln = f32(np.sqrt(f32(f32(f32(t[0] * t[0]) + f32(t[1] * t[1])) + f32(t[2] * t[2]))))
    t = [f32(x / ln) for x in t]
    b = [f32(n[1] * t[2] - n[2] * t[1]), f32(n[2] * t[0] - n[0] * t[2]), f32(n[0] * t[1] - n[1] * t[0])]
    reach = f32(0); c = [f32(0)] * 3
    for k in range(3):
        if count == 0: break
        c[k] = f32(f32(lo[k] + hi[k]) * f32(0.5))
        if f32(f32(hi[k] - lo[k]) * f32(0.5)) > reach: reach = f32(f32(hi[k] - lo[k]) * f32(0.5))
    if reach <= 0: spread = f32(0); reach = f32(1)
    return t, b, c, reach, spread


def _sphere_vtx(rec):
    f32 = np.float32
    p = [f32(x) for x in np.frombuffer(rec[0:12].tobytes(), '>f4')]
    w = struct.unpack('>I', rec[12:16].tobytes())[0]
    nr = []
    for i in range(3):
        v = (w >> (10 * i)) & 1023
        if v & 512: v -= 1024
        nr.append(f32(f32(v) / f32(511)))
    return p, nr


def _sphere_uv(sp, rec):
    """D936, Dab beanSphereUv (:6499)."""
    f32 = np.float32
    t, b, c, reach, spread = sp
    p, nr = _sphere_vtx(rec)
    d = [f32(f32(p[k] - c[k]) / reach) for k in range(3)]
    dot = lambda a, e: f32(f32(f32(a[0] * e[0]) + f32(a[1] * e[1])) + f32(a[2] * e[2]))
    s = f32(f32(f32(0.45) * dot(nr, t)) + f32(spread * dot(d, t)))
    w = f32(f32(f32(f32(0.45) * dot(nr, b)) + f32(spread * dot(d, b))) + f32(spread * f32(0.5)))
    r = f32(np.sqrt(f32(f32(s * s) + f32(w * w))))
    if r > f32(0.45):
        s = f32(s * f32(f32(0.45) / r)); w = f32(w * f32(f32(0.45) / r))
    return f32(f32(0.5) + s), f32(f32(0.5) - w)


def _tree_measure(raw):
    """Dab gebean.c beanTreeMeasure (:10863), f32/f64 as his C: axis = f64 running
    sum of the f32 x/z over the buffer / count; radius = mean distance of the
    vertices within 1 of the foot."""
    f = np.frombuffer(raw[:, 0:12].tobytes(), '>f4').reshape(len(raw), 3).astype(np.float32)
    n = len(f)
    ymin = np.float32(1e30)
    sx = sz = 0.0
    for x, y, z in f.tolist():
        sx += x; sz += z
        if np.float32(y) < ymin: ymin = np.float32(y)
    ax = np.float32(sx / n) if n else np.float32(0)
    az = np.float32(sz / n) if n else np.float32(0)
    rsum = 0.0; rn = 0
    lim = np.float32(ymin + np.float32(1))
    for x, y, z in f.tolist():
        if np.float32(y) < lim:
            dx = np.float32(np.float32(x) - ax); dz = np.float32(np.float32(z) - az)
            rsum += float(np.sqrt(np.float32(dx * dx + dz * dz))); rn += 1
    rad = np.float32(rsum / rn) if rn and rsum > 0 else np.float32(50)
    return f, ax, az, rad, ymin


def _tree_uvs(tree, stride, idx, pos):
    """Dab gebean.c beanTreeUvs (:10909) for one triangle: idx its 3 indices, pos its
    3 positions before any instance matrix (f32). Returns UV[3,2] f32."""
    f, ax, az, rad, ymin = tree
    nv = len(f)
    uv = np.zeros((3, 2), np.float32)
    dist = lambda i: np.sqrt(np.float32(np.float32(f[i, 0] - ax) ** 2 + np.float32(f[i, 2] - az) ** 2))
    if stride == 20:
        for k in range(3):
            card = int(idx[k]) & ~3
            if card + 3 >= nv: continue
            near0 = np.float32(dist(card) + dist(card + 1)); near1 = np.float32(dist(card + 2) + dist(card + 3))
            uv[k, 0] = 1 if ((int(idx[k]) & 2) != 0) == bool(near1 < near0) else 0   # base = pair nearer the trunk
            uv[k, 1] = 0 if int(idx[k]) & 1 else 1
        return uv
    tile = np.float32(2 * 2 * np.pi * float(rad))
    onaxis = [False] * 3; lo = np.float32(1); hi = np.float32(0)
    for k in range(3):
        dx = np.float32(pos[k, 0] - ax); dz = np.float32(pos[k, 2] - az)
        onaxis[k] = bool(np.float32(dx * dx + dz * dz) < np.float32(np.float32(rad * rad) * np.float32(0.0625)))
        uv[k, 0] = 0 if onaxis[k] else np.float32(float(np.arctan2(dz, dx)) / (2 * np.pi) + 0.5)
        uv[k, 1] = np.float32(ymin - pos[k, 1]) / tile
        if not onaxis[k]:
            lo = min(lo, uv[k, 0]); hi = max(hi, uv[k, 0])
    s = np.float32(0); n = 0
    for k in range(3):   # across the seam, carry the low side round
        if not onaxis[k]:
            if np.float32(hi - lo) > 0.5 and uv[k, 0] < 0.5: uv[k, 0] += np.float32(1)
            s = np.float32(s + uv[k, 0]); n += 1
    for k in range(3):   # the cone's tip: under the middle of its own face
        if onaxis[k]: uv[k, 0] = np.float32(s / np.float32(n)) if n else 0
    return uv


def _stream_insts(st, end):
    """Pass 0 of the walk (Dab gebean.c:3521-3538 + gebeanLevelTriangles' treevbs):
    the vertex buffers drawn under an instancing record 0x21, in first-seen order
    (at most 32). Same flow control as xbla_mesh."""
    ub = lambda b, o: struct.unpack('>I', b[o:o + 4])[0]
    pc = 0x24; vb = 0; inst = -1; numinsts = 0; treevbs = []; steps = 0
    while pc + 4 <= end and steps < 200000:
        steps += 1
        tag = ub(st, pc); size, typ = tag >> 16, (tag >> 8) & 0xff
        if size < 4 or pc + size > len(st): break
        if typ == 0x16: pc = ub(st, pc + 8); continue
        if typ == 0x19: pc = ub(st, pc + 4); continue
        if typ == 0x1d: break
        if typ == 0x17 and size >= 12 and ub(st, pc + 4) == 2: pc = ub(st, pc + 8); continue
        if typ == 0x21 and size >= 80:
            if numinsts < 256: inst = numinsts; numinsts += 1
        elif typ == 0x25: inst = -1
        if typ == 0x2e and size >= 12: vb = ub(st, pc + 8)
        elif typ in (0x01, 0x30) and size >= 16 and inst >= 0:
            if vb not in treevbs and len(treevbs) < 32: treevbs.append(vb)
        pc += size
    return treevbs


def xbla_mesh(path, draws=None, uvscale=1024, water=None, blends=None, model=False, atests=None, uv20=False, masks=None,
              drawlist=None, glass=None, vbinfo=None, spheres=None, bones=None, pose=None, skin=None,
              posenames=None):
    """Rendergraph walk (same as xbla_spatial.xbla_triangles) but also returns UV + colour per vertex.
    Returns P[N,3,3] f64, UV[N,3,2] f64 (units of one texture repeat), COL[N,3,4] u8 (RGBA), ORD[N].
    With a `water` list, stride-36 draws are decoded too (Dab's ge-bean.md: a level's
    stride 36 is water -- packed word, position +4, normal +16, UV +20 at the level's
    scale, tangent +24, second pair +28, colour +32; the material's last picture is
    the colour) and a per-triangle bool mask is appended to `water` per draw."""
    c = Caff(path)
    data, gpu, st = xs._pool(c, '.data'), xs._pool(c, '.gpu'), xs._pool(c, '.stream')
    texs = list(x360tex.read_textures(c)); ntex = len(texs)
    tarea = [t['w'] * t['h'] for t in texs]; tname = [t['aname'] for t in texs]   # D934: Dab's names
    ub = lambda b, o: struct.unpack('>I', b[o:o + 4])[0]
    ibs = {}
    for o in range(0, len(data) - 16, 4):
        obj, off, size, kind = struct.unpack('>IIII', data[o:o + 16])
        w = 4 if kind == 6 else 2
        if kind not in (1, 6) or size == 0 or size % w or off + size > len(gpu) or obj >= len(data):
            continue
        ibs.setdefault(obj, (off, size, w))
    end = min(ub(st, 4), len(st)); pc = 0x24; vb = 0; tex = -1; inst = -1
    treevbs = [] if model else _stream_insts(st, end)
    insts = []   # 0x21 row-vector world matrices, translation last (Dab gebean.c:3521)
    passblend = 0; secend = 0; secblend = 0   # Dab gebean.c:3321-3358
    alphatest = 0; alpharef = 0   # persist across draws (gebean.c:3324-3325)
    masktex = -1; maskslot = 0    # the material's other picture (gebean.c:3466-3477, D925)
    vs = 0                        # D933: the last vertex shader record (gebean.c:3401-3405)
    ownmat = 0                    # D936: a material set since the vertex shader was (gebean.c:3404, :3434)
    pal = b''; remap = []         # D937: bone palette (0x13) and remap (0x12), gebean.c:3387-3398, :3508-3519
    outP, outU, outC, outO = [], [], [], []
    cache = {}

    def getvb(desc):
        if desc in cache: return cache[desc]
        r = None
        if desc + 16 <= len(data):
            stride, off, size = ub(data, desc), ub(data, desc + 8), ub(data, desc + 12)
            ok36 = stride == 36 and water is not None
            okm = model and stride in (16, 20, 24, 28, 32, 36)
            # a level's 16/20/28 read as Dab's beanVertex reads any file's (gebean.c:11092, D924)
            if (okm or (not model and (stride in (16, 20, 24, 28, 32) or ok36))) and off + size <= len(gpu):
                n = size // stride
                raw = np.frombuffer(gpu, np.uint8, count=n * stride, offset=off).reshape(n, stride)
                # model (Dab beanVertex): pos@0; 24 uv@16 col@20; 32 uv@24 col last 4;
                # 28 uv@24 or col@24 (beanReadVb col28: byte 24 is 0xff on every vertex);
                # 36 uv@28 col last 4; 20 col@16 no uv (uv20: uv@16 no col); 16 neither
                if model or stride in (16, 20, 28):
                    p0 = 0
                    col28 = stride == 28 and bool((raw[:, 24] == 0xff).all())
                    u0 = {24: 16, 28: -1 if col28 else 24, 32: 24, 36: 28, 20: 16 if uv20 else -1}.get(stride, -1)
                    c0 = {24: 20, 28: 24 if col28 else -1, 32: 28, 36: 32, 20: -1 if uv20 else 16}.get(stride, -1)
                else:
                    p0, u0 = (4, 20) if stride == 36 else (0, 16)
                    c0 = stride - 4
                pos = np.frombuffer(raw[:, p0:p0 + 12].tobytes(), '>f4').reshape(n, 3).astype(np.float64)
                if u0 >= 0:
                    uv = np.frombuffer(raw[:, u0:u0 + 4].tobytes(), '>i2').reshape(n, 2).astype(np.float64) / float(uvscale)
                else:
                    uv = np.zeros((n, 2))
                # last 4 bytes: A B G R -- Dab's beanColour() (gebean.c): "Bean stores
                # the bytes alpha, blue, green, red" (read as ARGB, the sniper's wooden
                # stock came out blue).  We had read them A R G B: R/B swapped.
                if c0 >= 0:
                    col = raw[:, c0:c0 + 4]
                    rgba = np.stack([col[:, 3], col[:, 2], col[:, 1], col[:, 0]], 1)
                else:
                    rgba = np.full((n, 4), 255, np.uint8)
                r = (pos, uv, rgba, (not model) and stride == 36, raw, stride, off)
        cache[desc] = r
        return r

    steps = 0
    while pc + 4 <= end and steps < 200000:
        steps += 1
        tag = ub(st, pc); size, typ = tag >> 16, (tag >> 8) & 0xff
        if size < 4 or pc + size > len(st): break
        blend = secblend if (secend and pc < secend) else passblend     # gebean.c:3358
        if typ == 0x1a and size >= 8:
            # pass of what follows, low byte: 1 opaque, 2 blended, 3 both (0x15 sections)
            passblend = int((ub(st, pc + 4) & 0xff) == 2); secend = 0; blend = passblend   # gebean.c:3406-3414
        elif typ == 0x15 and size >= 12:
            secend = ub(st, pc + 4); secblend = int((ub(st, pc + 8) & 0xff) == 2)   # gebean.c:3415-3419
        elif typ == 0x0c and size >= 12 and ub(st, pc + 4) == 0x64:
            alpharef = min(ub(st, pc + 8), 0xff)   # alpha test reference, gebean.c:3420-3423
        elif typ == 0x0c and size >= 12 and ub(st, pc + 4) == 0x60:
            alphatest = int(ub(st, pc + 8) != 0)   # alpha test on/off, gebean.c:3424-3427
        if typ == 0x16: pc = ub(st, pc + 8); continue
        if typ == 0x19: pc = ub(st, pc + 4); continue
        if typ == 0x1d: break
        if typ == 0x17 and size >= 12 and ub(st, pc + 4) == 2: pc = ub(st, pc + 8); continue
        if typ == 0x21 and size >= 80:
            if len(insts) < 256:
                insts.append(np.frombuffer(st, '>f4', count=16, offset=pc + 16).astype(np.float32))
                inst = len(insts) - 1
        elif typ == 0x25: inst = -1
        if typ == 0x02: vs = ub(st, pc + 4) if size >= 8 else 0; ownmat = 0
        elif typ == 0x2d and size >= 20: ownmat = 1
        elif typ == 0x12 and size >= 12:
            cnt = min(struct.unpack('>H', st[pc + 8:pc + 10])[0], 64)
            remap = [struct.unpack('>H', st[pc + 12 + 8 * k:pc + 14 + 8 * k])[0] for k in range(cnt) if pc + 12 + 8 * k + 2 <= len(st)]
        elif typ == 0x13 and size >= 12:
            cnt = min(struct.unpack('>H', st[pc + 8:pc + 10])[0], 64)
            if pc + 12 + cnt > len(st): cnt = 0
            pal = bytes(st[pc + 12:pc + 12 + cnt])
        if (drawlist is not None and typ in (0x01, 0x30) and size >= 16
                and (not model or typ == 0x01 or size < 20 or struct.unpack('>i', st[pc + 16:pc + 20])[0] <= 1)):
            # D933: Dab's draw list (gebean.c:3539-3569): (pc, picture, vertex shader, blend, alpha test)
            drawlist.append((pc, tex if 0 <= tex < ntex else -1, vs, int(bool(blend)), 0x100 | alpharef if alphatest else 0))
        if typ == 0x2e and size >= 12: vb = ub(st, pc + 8)
        elif typ == 0x2d and size >= 20:
            cnt = (size - 12) // 8
            vals = [ub(st, pc + 12 + 8 * k) for k in range(cnt)]
            tex = material_texture(vals, cnt, st, pc, tarea, tname)
            masktex = -1; maskslot = 0
            for k in range(cnt):
                if vals[k] != tex and masktex < 0:
                    masktex = vals[k]; maskslot = ub(st, pc + 16 + 8 * k) >> 16
            if glass is not None and blend and 0 <= tex < ntex and tname[tex] not in _GLASS:
                # D934 (Dab gebean.c:3479): a pane under one of the shared maps, in the blended pass
                for k in range(cnt):
                    nm = tname[vals[k]] if 0 <= vals[k] < ntex else ''
                    if nm in _GLASS:
                        glass[tex] |= 1 | (2 if nm in ('_0x00B5FD45.bin', '_0x00B5FD45.bmp.bin') else 0)
        elif typ in (0x01, 0x30) and size >= 16:
            # a model's instanced draw is drawn as it is (Dab reads insts only in gebeanLevelTriangles)
            prim, count, ib = ub(st, pc + 4), ub(st, pc + 8), ub(st, pc + 12)
            v = getvb(vb); row = ibs.get(ib)
            if v is not None and row and count >= 3 and count * row[2] <= row[1]:
                off, _, w = row
                idx = np.frombuffer(gpu, '>u4' if w == 4 else '>u2', count=count, offset=off).astype(np.int64)
                if prim == 4: tri = idx[:count // 3 * 3].reshape(-1, 3)
                elif prim == 13:
                    q = idx[:count // 4 * 4].reshape(-1, 4); tri = np.concatenate([q[:, [0, 1, 2]], q[:, [0, 2, 3]]])
                elif prim == 5: tri = np.stack([np.full(count - 2, idx[0]), idx[1:-1], idx[2:]], 1)
                else: tri = np.zeros((0, 3), np.int64)
                if len(tri):
                    tri = tri[(tri < len(v[0])).all(1)]
                    P = v[0][tri]
                    ok = np.isfinite(P).all((1, 2)) & (np.abs(P) < 1e8).all((1, 2))
                    U = v[1][tri][ok]; P = P[ok]
                    if not model and v[5] in (20, 28) and vb in treevbs:
                        # D926: a tree's UVs are made from its geometry (Dab beanTreeUvs)
                        tree = _tree_measure(v[4])
                        Pf = P.astype(np.float32)
                        U = np.array([_tree_uvs(tree, v[5], t3, p3) for t3, p3 in zip(tri[ok], Pf)],
                                     np.float64).reshape(-1, 3, 2)
                    # D936: a sphere-mapped model draw (Dab beanDrawIsSphereMapped): UVs from the normals
                    sph = model and ownmat and 0 <= tex < ntex and (v[5] == 16 or (v[5] == 20 and not uv20))
                    if sph:
                        sp = _sphere_frame(v[4], tri)
                        U = np.array([[_sphere_uv(sp, v[4][k]) for k in t3] for t3 in tri[ok]], np.float64).reshape(-1, 3, 2)
                    if spheres is not None: spheres.append(np.full(int(ok.sum()), int(bool(sph))))
                    if bones is not None:
                        # D937: each vertex's palette bone (remapped after the walk)
                        bb = np.full((int(ok.sum()), 3), -1, np.int64)
                        if v[5] in (28, 32, 36):
                            s16 = (v[4][:, 12].astype(np.int64) << 8) | v[4][:, 13]
                            slot = np.where((s16 == 0xf000) | (s16 // 3 >= 64), -1, s16 // 3)
                            pb = np.array([pal[x] if 0 <= x < len(pal) else -1 for x in slot.tolist()], np.int64)
                            bb = pb[tri[ok]]
                        bones.append(bb)
                    if skin is not None:
                        # D941: all four palette slots' bones and their weights per vertex
                        b4 = np.full((int(ok.sum()), 3, 4), -1, np.int64)
                        w4 = np.zeros((int(ok.sum()), 3, 4), np.int64); w4[:, :, 0] = 255
                        if v[5] in (28, 32, 36):
                            rw = v[4]
                            for j in range(4):
                                s4 = (rw[:, 12 + 2 * j].astype(np.int64) << 8) | rw[:, 13 + 2 * j]
                                sl = np.where((s4 == 0xf000) | (s4 // 3 >= 64), -1, s4 // 3)
                                pj = np.array([pal[x] if 0 <= x < len(pal) else -1 for x in sl.tolist()], np.int64)
                                b4[:, :, j] = pj[tri[ok]]
                                if v[5] == 36:
                                    w4[:, :, j] = rw[:, 23 - j].astype(np.int64)[tri[ok]]
                        skin.append((b4, w4))
                    if not model and inst >= 0:
                        # placed by the record's matrix, f32 in his order: x*m0 + y*m4 + z*m8 + m12
                        mx = insts[inst]; Pf = P.astype(np.float32)
                        x, y, z = Pf[:, :, 0], Pf[:, :, 1], Pf[:, :, 2]
                        P = np.stack([((x * mx[a] + y * mx[4 + a]) + z * mx[8 + a]) + mx[12 + a] for a in range(3)], 2).astype(np.float64)
                    outP.append(P); outU.append(U); outC.append(v[2][tri][ok])
                    outO.append(np.full(int(ok.sum()), tex if 0 <= tex < ntex else -1))
                    if blends is not None: blends.append(np.full(int(ok.sum()), bool(blend)))
                    if draws is not None: draws.append(np.full(int(ok.sum()), pc))
                    if vbinfo is not None:
                        # D935: vertex buffer .gpu offset + the three vertex indices (Dab's per-file fixes)
                        vbinfo.append(np.concatenate([np.full((int(ok.sum()), 1), v[6], np.int64), tri[ok].astype(np.int64)], 1))
                    if water is not None: water.append(np.full(int(ok.sum()), v[3]))
                    if atests is not None: atests.append(np.full(int(ok.sum()), 0x100 | alpharef if alphatest else 0))
                    if masks is not None:
                        # D925 (Dab gebean.c:11027): alpha-tested level stride 32, second picture in slot 1
                        cnt_ok = int(ok.sum())
                        if (not model) and alphatest and v[5] == 32 and maskslot == 1 and 0 <= masktex < ntex and 0 <= tex < ntex:
                            rw = v[4][tri[ok]]
                            muv = np.frombuffer(rw[:, :, 20:24].tobytes(), '>i2').reshape(cnt_ok, 3, 2).astype(np.float64) / float(uvscale)
                            masks.append((np.full(cnt_ok, masktex), muv, rw[:, :, 24].copy()))
                        else:
                            masks.append((np.full(cnt_ok, -1), np.zeros((cnt_ok, 3, 2)), np.zeros((cnt_ok, 3), np.uint8)))
        pc += size
    if bones is not None and remap:
        for bb in bones:
            ok2 = (bb >= 0) & (bb < len(remap))
            bb[ok2] = np.array(remap, np.int64)[bb[ok2]]
    if skin is not None and remap:
        for bb, _ in skin:
            ok2 = (bb >= 0) & (bb < len(remap))
            bb[ok2] = np.array(remap, np.int64)[bb[ok2]]
    if posenames is not None:
        # D942, Dab beanLoad: asset 2's .data pool (asset ids 1-based), SKEL_ / BEAN_ strings in order
        posenames[:] = []
        for fi, f in enumerate(c.files):
            if f[0] != 2 or not f[3] or c.sects[f[3] - 1][0] != '.data':
                continue
            for sname in c.blob(fi).split(b'\0'):
                if len(posenames) < 32 and len(sname) > 5 and sname[:5] in (b'SKEL_', b'BEAN_'):
                    posenames.append(sname[:31].decode('latin1'))
            break
    if pose is not None:
        # D937, Dab beanReadPose: the skeleton's bind positions
        pose[:] = []
        at = data.find(b'pose\0\0\0\0')
        while at >= 0 and at % 4: at = data.find(b'pose\0\0\0\0', at + 1)
        if at >= 0 and at + 0x38 <= len(data):
            cnt = min(ub(data, at + 0x18), 32); ent = ub(data, at + 0x34)
            for b in range(cnt):
                if ent + 52 * b + 52 > len(data): break
                pose.append(struct.unpack('>3f', data[ent + 52 * b + 12:ent + 52 * b + 24]))
    cat = lambda L, s: np.concatenate(L) if L else np.zeros(s)
    return cat(outP, (0, 3, 3)), cat(outU, (0, 3, 2)), cat(outC, (0, 3, 4)).astype(np.uint8), cat(outO, (0,)).astype(int), c


def split_fit(P, UV, COL, ORD, texinfo, lim=30000, depth=4, flag=None):
    """Split triangles whose texture span cannot be stated in s10.5 texels
    (|s|,|t| <= 32767 after centring) into four, recursively; a tiled XBLA
    face on a 1024 texture only fits about two repeats per triangle."""
    def span_ok(uv, o):
        info = texinfo.get(int(o))
        if info is None: return True
        su = (uv[:, 0].max() - uv[:, 0].min() + 1) * info['w'] * 32
        sv = (uv[:, 1].max() - uv[:, 1].min() + 1) * info['h'] * 32
        return su <= 2 * lim and sv <= 2 * lim
    oP, oU, oC, oO, oF = [], [], [], [], []
    fl = flag if flag is not None else np.zeros(len(P), int)
    stack = [(P[k], UV[k], COL[k].astype(float), ORD[k], 0, fl[k]) for k in range(len(P))]
    while stack:
        p, uv, c, o, d, f = stack.pop()
        if d == 0 and not span_ok(uv / 16.0, o):
            oP.append(p); oU.append(uv); oC.append(c); oO.append(o); oF.append(f); continue   # hopeless span: leave for the drop path
        if d >= depth or span_ok(uv, o):
            oP.append(p); oU.append(uv); oC.append(c); oO.append(o); oF.append(f); continue
        m = lambda a, i, j: (a[i] + a[j]) / 2
        mp = [m(p, 0, 1), m(p, 1, 2), m(p, 2, 0)]
        mu = [m(uv, 0, 1), m(uv, 1, 2), m(uv, 2, 0)]
        mc = [m(c, 0, 1), m(c, 1, 2), m(c, 2, 0)]
        for tri in ((0, 'a', 'c'), ('a', 1, 'b'), ('c', 'b', 2), ('a', 'b', 'c')):
            pick = lambda arr, mid, v: arr[v] if isinstance(v, int) else mid['abc'.index(v)]
            stack.append((np.array([pick(p, mp, v) for v in tri]), np.array([pick(uv, mu, v) for v in tri]),
                          np.array([pick(c, mc, v) for v in tri]), o, d + 1, f))
    if not oP:
        r = (P, UV, COL, ORD)
        return r + (fl,) if flag is not None else r
    r = (np.array(oP), np.array(oU), np.clip(np.array(oC), 0, 255).astype(np.uint8), np.array(oO))
    return r + (np.array(oF, int),) if flag is not None else r
