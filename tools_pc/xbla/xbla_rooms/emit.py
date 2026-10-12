"""Emit pass: per-room DL/vertex-blob generation, hybrid N64 keep, pccg
rebuild, and the analyze/emit driver commands."""
import collections, csv, os, struct, sys
import numpy as np
import x360tex
import xbla_spatial as xs
from caff import Caff
from .assign import assign
from .census import slot_dims
from .decals import lift_vec, mark_decals
from .mesh import split_fit, xbla_mesh
from .n64_filter import n64_filter
from . import backdrop, texfix
from .seg import build_grid, common, deflate, inflate, level_uv_scale, room_n64


def s16(x):
    return int(max(-32768, min(32767, round(x))))


def color_gain(n64c, xlac, lo=0.4, hi=1.8):
    """Per-channel gain bringing the XBLA albedo means to the N64 room's baked
    brightness (N64 vertex colours are baked light; XBLA's are flat albedo)."""
    g = []
    for ch in range(3):
        m = float(n64c[:, ch].mean()) if len(n64c) else 0.0
        x = float(xlac[:, ch].mean()) if len(xlac) else 0.0
        g.append(max(lo, min(hi, m / x)) if x > 16.0 else 1.0)
    return g


def emit_room(seg, ri, P, UV, COL, ORD, slot_of_ord, texinfo, gain, flipv, n64prim=None, vbase=b'', clampv=None, decal=None, bd_ords=()):
    """Return (vertex_blob_raw, dl_raw, stats) for room ri.  Each XBLA ordinal
    draws through its own slot texnum; alpha-bearing textures form a second
    group with ALPHACMP enabled (the room's own othermode plus the test bit,
    alpha ref from the room's word or 0x80).  `n64prim` (kept N64 DL words,
    see n64_filter) is drawn first; `vbase` (the room's N64 vertex blob) then
    sits at the start of the vertex blob so those words' G_VTX stay valid."""
    pos = seg.rooms[ri][3]
    g0 = inflate(seg.d, seg.rooms[ri][1])
    words = [g0[k:k + 8] for k in range(0, len(g0), 8)]
    head = []; c0w0 = {}; b0w0 = None; room_om = 0
    for w in words:
        op = w[0]
        if op == 0xB1: break
        if op == 0xC0:
            c0w0.setdefault('w0', w[:4]); continue
        if op == 0xBA:
            # keep it in the head too: opaque groups must not inherit the
            # previous room's othermode-H (cycle type, TLUT, filter, LOD)
            b0w0 = w[:4]; room_om = struct.unpack('>I', w[4:8])[0]
            if w[:4] == bytes.fromhex('ba001001'):
                w = w[:4] + bytes(4)   # TEXTLOD -> G_TL_TILE: slot textures have no mips
        if op == 0x04: continue
        head.append(w)
    tw0 = c0w0.get('w0', bytes.fromhex('c0080002'))
    # Slot texnums carry N64 placeholder data, so a MIPMAP (type 2) command
    # builds its lower mips from garbage and the surface flips with distance.
    # Use TEXTURETYPE_TILE (3): one image, which the pack then replaces.
    # Never inherit the room's texture word either (gsSPUseTexture: cms 22-23,
    # cmt 20-21, tiles 18-19, shifts 14-17, shiftt 10-13, type 0-2): Dam rooms
    # 119/134 carry c00bfc00 = shift s/t 15 (x2 scale), so their XBLA tris
    # sampled at double scale and did not line up with neighbouring rooms.
    # Canonical: wrap/wrap, 2 tiles, no shift, TEXTURETYPE_TILE (3).
    tw0 = bytes.fromhex('c0080003')
    if b0w0 is None:
        b0w0 = bytes.fromhex('ba001402')
    g = np.array(gain, float)
    for ch in range(3):
        COL[:, :, ch] = np.clip(COL[:, :, ch] * g[ch], 0, 255).astype(np.uint8)
    # the room's own combiner / render mode (head), the base of the cutout state
    cc_w0, cc_w1 = 0xFC26A004, 0x1FFC93FC
    rm_l = 0x0C182078                                 # G_RM_AA_ZB_OPA_SURF (Dam's common mode)
    for w in head:
        if w[0] == 0xFC: cc_w0, cc_w1 = struct.unpack('>II', w)
        if w[:4] == bytes.fromhex('b900031d'): rm_l = struct.unpack('>I', w[4:8])[0]
    vbuf = bytearray(vbase); dl = bytearray(n64prim or b'') + b''.join(head)
    # XBLA winding does not follow the N64 convention per face (~20% of matched
    # faces are opposite), so draw both sides: G_CLEARGEOMETRYMODE CULL_FRONT|BACK
    dl += struct.pack('>II', 0xB6000000, 0x00003000)
    # Dab gebeanstage.c:1400: XBLA room tris always draw depth-tested, written
    # (AA_ZB_OPA_SURF 0x0c182078; cut-out 0x0c183078).  Dam's far-scenery N64
    # rooms (5, 19, 22, 23, 35) carry 0x0c182048 (no Z_CMP/Z_UPD: painted first
    # on the N64); inheriting it drew their XBLA mountains over near terrain.
    rm_l = 0x0C182078
    dl += struct.pack('>II', 0xB900031D, rm_l)
    # Same for the combiner (Dab gebeanstage.c:1380, 0xfc26a004 0x1ffc93fc):
    # Dam room 134's N64 head is untextured (shade only, FC FFFE7838), and
    # inheriting it drew its XBLA cliff + trees as flat vertex-colour white.
    # ...but cycle 1 TEXEL0 only (colour and alpha): Dab's word is GE's mip
    # blend (TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0, and fast3d's LOD_FRACTION is
    # 1.0 with TL_LOD off / distance-driven with it on, so XBLA surfaces showed
    # tile 1 = the N64 slot dummy's mip, not the HD picture (textures that
    # 'change size' as Bond moves).  Cycle 2 and the cut-out/blend alpha edits
    # in set_state are unchanged.
    cc_w0, cc_w1 = 0xFCFFFE04, 0xFFFCF3FC
    dl += struct.pack('>II', cc_w0, cc_w1)
    # TEXTDETAIL clamp (room 119's head sets G_TD_DETAIL, ba001102 00040000)
    dl += struct.pack('>II', 0xBA001102, 0)
    nv = len(vbase) // 16; nt = 0; dropped = 0; drop_tex = drop_st = drop_xyz = 0; alpha_swapped = False

    # `decal` is a bit field: 1 = decal, 2 = the draw's material blend (Dab draw->blend)
    _fl = np.zeros(len(ORD), int) if decal is None else np.asarray(decal).astype(int)
    DEC = (_fl & 1) > 0; BLD = (_fl & 2) > 0
    LIFT = lift_vec(P) * DEC[:, None]
    cur = [False, False]    # (alpha cc mode, decal mode) currently in the DL; alpha: False/True(cut-out)/'blend'

    def set_state(alpha, decal):
        # Decal (Dab gebeanstage.c): the room's render mode with ZMODE_DEC (bits
        # 10-11) and Z_UPD; the decal mode is drawn after its base, lifted off it
        nonlocal dl
        if cur == [alpha, decal]: return
        if alpha != cur[0]:
            if alpha == 'blend':
                # blended pass (Dab): alpha = TEXEL0 * SHADE alpha, no cut
                dl += struct.pack('>II', cc_w0 & ~((7 << 12) | (7 << 9)) | (1 << 12) | (4 << 9),
                                  cc_w1 & ~((7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 7)
                                  | (7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 0)
            elif alpha:
                dl += struct.pack('>II', cc_w0 & ~((7 << 12) | (7 << 9)) | (7 << 12) | (7 << 9),
                                  cc_w1 & ~((7 << 21) | (7 << 18) | (7 << 12) | (7 << 9) | (7 << 3) | 7)
                                  | (7 << 21) | (7 << 18) | (7 << 12) | (1 << 9) | (7 << 3) | 0)
            else:
                dl += struct.pack('>II', cc_w0, cc_w1)
        # blended: AA_ZB_XLU_SURF (depth tested, no depth write, source alpha over the rest)
        mode = BLEND_RM if alpha == 'blend' else rm_l | (0x1000 if alpha else 0) | (0x0C00 | 0x20 if decal else 0)
        dl += struct.pack('>II', 0xB900031D, mode)
        cur[:] = [alpha, decal]

    def group(tns, alpha, decal=False):
        nonlocal dl, nv, nt, dropped, alpha_swapped, drop_st, drop_xyz
        for o, sel in tns:
            info = texinfo[o]
            W, H = info['w'], info['h']
            # t clamped for a cut-out kept within one repeat (clamp_cutouts):
            # bits 20-21 of the texture word are t's mode, 1 = clamp (Dab)
            cw0 = tw0 if o not in (clampv or {}) else struct.pack('>I', struct.unpack('>I', tw0)[0] | 0x00100000)
            dl += cw0 + struct.pack('>I', slot_of_ord[info['ord']])
            set_state(alpha, decal)
            alpha_swapped = alpha_swapped or alpha
            batch, tris = {}, []

            def flush():
                nonlocal dl, nv, nt
                if not tris: return
                n = len(batch)
                first = len(vbuf)
                for key in batch:
                    vbuf.extend(struct.pack('>hhhhhh4B', *key))
                dl += struct.pack('>BBHI', 0x04, (n - 1) << 4, n * 16, 0x0E000000 + first)
                for j in range(0, len(tris), 4):
                    grp = tris[j:j + 4] + [(0, 0, 0)] * (4 - len(tris[j:j + 4]))
                    w0 = 0xB1000000 | (grp[3][2] << 12) | (grp[2][2] << 8) | (grp[1][2] << 4) | grp[0][2]
                    w1 = 0
                    for q in range(4): w1 |= (grp[q][0] << (8 * q)) | (grp[q][1] << (8 * q + 4))
                    dl += struct.pack('>II', w0, w1)
                nv += n; nt += len(tris)
                batch.clear(); tris.clear()
            def tri_keys(k, u0, v0):
                """-> (keys, reason): reason None, 'xyz' or 'st'."""
                keys = []
                for q in range(3):
                    x, y, z = P[k][q] + LIFT[k] - pos
                    u = UV[k][q, 0] - u0; v = UV[k][q, 1] - v0
                    if flipv: v = -(UV[k][q, 1] - np.floor(UV[k][:, 1].max()))
                    s, t = round(u * W * 32), round(v * H * 32)
                    if not all(abs(c) < 32767 for c in (x, y, z)):
                        return None, 'xyz'
                    if not (-32768 <= s <= 32767 and -32768 <= t <= 32767):
                        return None, 'st'
                    c = COL[k][q]
                    keys.append((s16(x), s16(y), s16(z), 0, s, t, int(c[0]), int(c[1]), int(c[2]), int(c[3])))
                return keys, None

            # s/t are centred per BATCH: one whole-repeat offset for every tri
            # of a G_VTX batch while they fit, so neighbours share vertices
            # (per-tri centring gave shared corners different s/t keys and
            # ~2.2 verts/tri).  A tri that does not fit the batch offset starts
            # a new batch centred on its own span midpoint, so
            # |s|,|t| <= (span/2 + 0.5) repeats -- the bound split_fit sizes for.
            boff = None
            for k in sel:
                own = (np.round((UV[k][:, 0].min() + UV[k][:, 0].max()) / 2),
                       clampv[o] if o in (clampv or {}) else np.round((UV[k][:, 1].min() + UV[k][:, 1].max()) / 2))
                keys, why = tri_keys(k, *boff) if boff is not None else (None, 'st')
                if keys is not None and len(set(batch) | set(keys)) > 15:
                    keys = None
                if keys is None:
                    flush(); boff = own
                    keys, why = tri_keys(k, *boff)
                if keys is None:
                    dropped += 1
                    if why == 'xyz': drop_xyz += 1
                    else: drop_st += 1
                    continue
                idx = []
                for kk in keys:
                    if kk not in batch: batch[kk] = len(batch)
                    idx.append(batch[kk])
                tris.append(tuple(idx))
            flush()

    opaque = collections.defaultdict(list); alpha = collections.defaultdict(list)
    blend = collections.defaultdict(list); bdrop = collections.defaultdict(list)
    dopaque = collections.defaultdict(list); dalpha = collections.defaultdict(list)
    for k in range(len(ORD)):
        o = int(ORD[k])
        if o < 0 or o not in texinfo:
            dropped += 1; drop_tex += 1; continue
        if o in bd_ords:
            continue          # drawn from its own blob (backdrop.build_blob), not in a room
        if tri_blended(texinfo[o], COL[k], BLD[k]):
            blend[o].append(k); continue
        d = (dalpha if texinfo[o]['alpha'] else dopaque) if DEC[k] else (alpha if texinfo[o]['alpha'] else opaque)
        d[o].append(k)
    group(sorted(opaque.items()), False)
    group(sorted(alpha.items()), True)
    group(sorted(dopaque.items()), False, True)
    group(sorted(dalpha.items()), True, True)
    group(sorted(blend.items()), 'blend')
    if bdrop:
        # backdrop (D905): unfogged (GoldenEye's fog colour + far plane turn the
        # panorama into a flat slab) and alpha-blended last, so its faded top
        # edge melts into the sky drawn before the rooms
        dl += struct.pack('>II', 0xB6000000, 0x00010000)      # clear G_FOG
        group(sorted(bdrop.items()), 'blend')
        dl += struct.pack('>II', 0xB7000000, 0x00010000)      # set G_FOG (fogRenderSetFogMode sets it for every room)
    set_state(False, False)   # leave the room's state as its head set it
    dl += struct.pack('>II', 0xB8000000, 0)
    return bytes(vbuf), bytes(dl), dict(verts=nv, tris=nt, dropped=dropped, drop_tex=drop_tex, drop_st=drop_st, drop_xyz=drop_xyz,
                                        bd_tris=sum(len(v) for v in bdrop.values()), opaque_tex=len(opaque), alpha_tex=len(alpha), blend_tex=len(blend), blend_tris=sum(len(v) for v in blend.values()),
                                        cut_tris=sum(len(v) for v in alpha.values()) + sum(len(v) for v in dalpha.values()),
                                        opq_tris=sum(len(v) for v in opaque.values()) + sum(len(v) for v in dopaque.values()), alpha_dl=alpha_swapped, decal_tris=int(DEC.sum()))


def rebuild(seg, repl):
    """repl: {room: (vtx_raw, dl_raw, sec_raw|None)} -> new seg bytes (primary DL
    replaced; secondary replaced by sec_raw, or dropped when None)."""
    d = seg.d
    blobs = {}
    for ri, (p, pr, se, pos) in enumerate(seg.rooms):
        if ri in repl:
            blobs[p] = deflate(repl[ri][0])
            blobs[pr] = deflate(repl[ri][1])
            if se: blobs[se] = deflate(repl[ri][2]) if repl[ri][2] else b''
    pre = bytearray(d[:seg.prefix_end])
    newoff = {}
    body = bytearray()
    base = seg.prefix_end
    for off in sorted(seg.size):
        data = blobs.get(off, seg.blob(off))
        if data == b'' : newoff[off] = 0; continue
        newoff[off] = base + len(body)
        body += data + b'\0' * (-len(data) % 4)
    for ri, (p, pr, se, pos) in enumerate(seg.rooms):
        o = seg.table + 24 * ri
        for k, v in enumerate((p, pr, se)):
            nv = newoff.get(v, 0) if v else 0
            struct.pack_into('<I', pre, o + 4 * k, (0x0F000000 | nv) if nv else 0)
    if len(body) + base > 0x0F000000:
        raise SystemExit('rebuild: body %d exceeds the 24-bit blob-offset range' % len(body))
    return bytes(pre) + bytes(body)


def cmd_analyze(a):
    man, big, seg = common(a)
    rooms = room_n64(seg)
    grid, X64, R64, T64 = build_grid(rooms)
    path = os.path.join(a.dump, 'new', 'background', a.level, 'default.bin')
    uvs, src, hits = level_uv_scale(Caff(path), a.level)
    print('uv scale 1/%d (%s, literals %s)' % (uvs, src, hits))
    P, UV, COL, ORD, c = xbla_mesh(path, uvscale=uvs)
    print('xbla new triangles', len(P), 'n64 rooms', len(rooms), 'n64 tris', len(T64))
    room, how = assign(P, rooms, grid, X64, R64)
    np.savez_compressed(a.out, room=room, how=how)
    print('assigned by nearest N64 triangle:', int((how == 1).sum()), ' by nearest N64 surface:', int((how == 2).sum()),
          ' by nearest room box:', int((how == 3).sum()), ' unassigned:', int((how == 0).sum()))
    cnt = collections.Counter(room[room > 0].tolist())
    w = csv.writer(sys.stdout); w.writerow(['room', 'xbla_tris', 'n64_tris', 'pos', 'has_sec'])
    for i, n in sorted(cnt.items()):
        w.writerow([i, n, len(rooms[i]['T']), ' '.join('%d' % x for x in seg.rooms[i][3]), int(bool(seg.rooms[i][2]))])


FADE_ALPHA = 0xF0        # Dab's gebeanstage.c: a vertex alpha below this fades the triangle
OPAQUE_ALPHA = 0xF0      # Dab's xblatex.c XBLATEX_OPAQUE_ALPHA: a texel at/above this is opaque
SOFT_PERCENT = 1         # xblatex.c XBLATEX_SOFT_PERCENT: < 1% opaque texels = soft (glow, glass, haze)
BLEND_RM = 0x00504958    # G_RM_AA_ZB_XLU_SURF (both cycles)


def tri_blended(info, col, matblend=False):
    """Dab triFades() (+ soft pictures): drawn in the blended pass.  A soft
    picture always; a picture with alpha when a vertex alpha < FADE_ALPHA.
    The material half is `matblend`: the draw's blend from the 0x1a/0x15 records
    (mesh.xbla_mesh, gebean.c:3406-3419), per vertex in gebean.c:11114."""
    if info.get('soft') or matblend:
        return True
    return bool(info['alpha']) and bool((col[:, 3] < FADE_ALPHA).any())


def clamp_cutouts(UV, COL, ORD, room, texinfo):
    """Dab's clampCutouts() (gebeanstage.c): a cut-out picture whose triangles
    keep v within one repeat draws with t clamped, or the filter at its clear
    edge wraps round to the far edge (a line of opaque texels along the top of
    a card).  So does a fading picture (any vertex alpha < FADE_ALPHA) whose v
    starts at a repeat and runs on less than half past it, if the picture's
    first and last rows differ in mean alpha by 0x80 or more.  -> {ordinal:
    whole-repeat v shift}.  Not ported: his `blend` (blended-pass material)
    half of triFades(), which needs the material's render state."""
    out = {}
    use = room > 0
    for o, info in texinfo.items():
        if not info.get('alpha'):
            continue
        m = use & (ORD == o)
        if not m.any():
            continue
        v = UV[m][:, :, 1]
        vmin, vmax = float(v.min()), float(v.max())
        k = np.floor(vmin + 1.0 / 2048.0)
        fades = bool((COL[m][:, :, 3] < FADE_ALPHA).any())
        first, last = info.get('edge', (255, 255))
        if vmax <= k + 1.0 + 1.0 / 2048.0 or (fades and vmin <= k + 1.0 / 2048.0 and vmax < k + 1.5
                                              and abs(first - last) >= 0x80):
            out[o] = float(k)
    return out


WATER_TEXNUM = 1511      # GoldenEye's Dam/Complex water picture (tex.c animates it)
WATER_ORD = 200000       # ordinal key space for water pictures (never an XBLA texture ordinal)


def cmd_emit(a):
    import PIL.Image as Image
    man, big, seg = common(a)
    rooms = room_n64(seg)
    path = os.path.join(a.dump, 'new', 'background', a.level, 'default.bin')
    uvs, src, hits = level_uv_scale(Caff(path), a.level)
    print('uv scale 1/%d (%s, literals %s)' % (uvs, src, hits))
    wl = []
    bl = []
    P, UV, COL, ORD, c = xbla_mesh(path, uvscale=uvs, water=wl, blends=bl)
    BLEND = np.concatenate(bl) if bl else np.zeros(len(P), bool)
    WAT = np.concatenate(wl) if wl else np.zeros(len(P), bool)
    z = np.load(a.assign)
    room = z['room']
    # Water (stride 36) is not in the assignment (made without it): place it in
    # the room(s) that hold the N64 water (texnum 1511, room 35 on Dam), by the
    # nearest N64 water triangle, and draw it on texnum 1511 itself so tex.c's
    # 1511 water motion still runs; its picture is served as <stage>/1511.png.
    water_ord = {}
    if WAT.any():
        from scipy.spatial import cKDTree
        wt = [(ri, t) for ri, r in rooms.items() if len(r['T']) for t in r['T'][r['X'] == WATER_TEXNUM]]
        if not wt:
            raise SystemExit('emit: XBLA water present but no N64 room uses texnum %d' % WATER_TEXNUM)
        _, nn = cKDTree(np.array([t.mean(0) for _, t in wt])).query(P[WAT].mean(1))
        wroom = np.array([wt[j][0] for j in nn])
        assert len(room) == (~WAT).sum(), 'assignment does not match the non-water triangle count'
        full = np.zeros(len(P), int); full[~WAT] = room; full[WAT] = wroom; room = full
        for o in sorted({int(x) for x in ORD[WAT].tolist()}):
            water_ord[o] = WATER_ORD + o
        ORD = ORD.copy(); ORD[WAT] = [water_ord[int(o)] for o in ORD[WAT]]
        print('water: %d tris -> rooms %s, pictures %s, drawn on texnum %d'
              % (int(WAT.sum()), dict(collections.Counter(wroom.tolist())), sorted(water_ord), WATER_TEXNUM))
    # XBLA textures actually used by the geometry -> slots (census output).
    # Ordinals that never appear in the same room may share a slot (first-fit
    # graph colouring over the per-room co-occurrence graph); ordinals that
    # do co-occur always get distinct slots.
    used_ord = sorted({int(o) for o in ORD[room > 0].tolist() if 0 <= o < 100000})
    slots = [int(r['slot']) for r in csv.DictReader(open(a.slots)) if r.get('slot')]
    # The renderer normalises s/t by the slot dummy's tile size, not the pack
    # image's, so s/t are emitted in dummy texels.  A non-power-of-two dummy
    # gets the RC3 mask fold (part of every repeat clamped to an edge streak)
    # and a tiny one (1x1) turns any UV error into a flat colour: use only
    # power-of-two dummies of at least 16 texels a side.
    rom = open(a.rom, 'rb').read()
    rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(a.imagelist) if l.strip()]
    p2 = lambda v: v >= 16 and v & (v - 1) == 0
    sdim = {t: slot_dims(rom, rows, t) for t in slots}
    # Dab's stand-ins are all 32x32 (XBLATEX_TILE), s/t = UV * 32 * 32: use
    # exactly that, not whatever power-of-two size a free slot happens to be
    slots = [t for t in slots if sdim[t] == (32, 32)]
    room_ords = collections.defaultdict(set)
    for ri, o in zip(room.tolist(), ORD.tolist()):
        if ri > 0 and 0 <= o < 100000:   # water ordinals draw on their own texnum
            room_ords[ri].add(o)
    adj = {o: set() for o in used_ord}
    for s in room_ords.values():
        lst = sorted(s)
        for i in range(len(lst)):
            for j in range(i + 1, len(lst)):
                adj[lst[i]].add(lst[j]); adj[lst[j]].add(lst[i])
    color = {}
    for o in used_ord:
        k = 0
        while k in {color[n] for n in adj[o] if n in color}:
            k += 1
        color[o] = k
    if max(color.values()) >= len(slots):
        raise SystemExit('emit: co-occurring ordinals need %d slots, census gave %d'
                         % (max(color.values()) + 1, len(slots)))
    if len(slots) >= len(used_ord):
        # enough free texnums: one per ordinal, so no ordinal draws another's picture
        slot_of_ord = {o: slots[n] for n, o in enumerate(sorted(used_ord))}
    else:
        slot_of_ord = {o: slots[color[o]] for o in used_ord}
    print('ordinals', len(used_ord), '-> distinct slots', len({slot_of_ord[o] for o in used_ord}),
          '(%d shared pairs)' % (len(used_ord) - len({slot_of_ord[o] for o in used_ord})))
    # per-ordinal texture facts: size, alpha, decoded image
    texhdr = {n: h for n, h in enumerate(x360tex.read_textures(c))}
    texinfo = {}
    tdir = os.path.join(a.pack, 'textures', str(a.stage))
    os.makedirs(tdir, exist_ok=True)
    # Dab beanTexBlendedOnly() (gebean.c:4510), mapped: a picture with no alpha
    # of its own whose every placed triangle fades (a vertex alpha < FADE_ALPHA,
    # his triFades) is "blended only".  Approximation: we have no per-draw
    # material blend state, and tri_blended() is False for alpha-less pictures
    # by construction, so vertex fade stands in for his draw.blend.  No
    # glass-pane exclusion (a pane is soft or has alpha, so never a candidate).
    _pl = room > 0
    blended_only = set()
    for o in used_ord:
        m = _pl & (ORD == o)
        if m.any() and bool((COL[m][:, :, 3] < FADE_ALPHA).any(axis=1).all()):
            blended_only.add(o)
    bled, keyed = [], []
    for o in used_ord:
        h = texhdr[o]
        if h['gpu'] is None:
            continue
        if os.path.exists(os.path.join(tdir, '%04d.png' % slot_of_ord[o])):
            print('ordinal', o, 'shares slot', slot_of_ord[o], 'with an earlier ordinal (draws its picture)')
            texinfo[o] = dict(ord=o, w=sdim[slot_of_ord[o]][0], h=sdim[slot_of_ord[o]][1], alpha=False)
            continue
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        # Dab xblatex.c: alpha = not every texel >= 0xF0; soft = < SOFT_PERCENT % of them opaque
        if img.shape[2] == 4 and texfix.bleed_cutout(img):   # Dab gebean.c:4299
            bled.append(o)
        if o in blended_only:                                # Dab gebean.c:4754
            k4 = img if img.shape[2] == 4 else np.dstack([img, np.full(img.shape[:2], 255, np.uint8)])
            if texfix.key_stencil(k4):
                img = k4
                keyed.append(o)
        opq = int((img[:, :, 3] >= OPAQUE_ALPHA).sum()) if img.shape[2] == 4 else img.shape[0] * img.shape[1]
        tot = img.shape[0] * img.shape[1]
        alpha = opq < tot
        soft = opq * 100 < tot * SOFT_PERCENT
        im = Image.fromarray(img)
        if a.flipimg: im = im.transpose(Image.FLIP_TOP_BOTTOM)
        im.save(os.path.join(tdir, '%04d.png' % slot_of_ord[o]))
        sw, sh = sdim[slot_of_ord[o]]
        a4 = img[:, :, 3] if img.shape[2] == 4 else np.full(img.shape[:2], 255, np.uint8)
        texinfo[o] = dict(ord=o, w=sw, h=sh, alpha=alpha, soft=soft,   # w/h: dummy tile, the s/t unit
                          edge=(int(a4[0].mean()), int(a4[-1].mean())))
        print('ordinal', o, '-> slot', slot_of_ord[o], '%dx%d' % (h['w'], h['h']), 'tile %dx%d' % (sw, sh),
              'soft' if soft else 'alpha' if alpha else 'opaque')
    print('texfix: bleed-filled cut-outs %d (ordinals %s); keyed lettering %d (ordinals %s)' % (
        len(bled), bled, len(keyed), keyed))
    if water_ord:
        if len(water_ord) > 1:
            raise SystemExit('emit: %d water pictures; one texnum (%d) can serve only one' % (len(water_ord), WATER_TEXNUM))
        (o, wo), = water_ord.items()
        h = texhdr[o]
        img = x360tex.decode(h['gpu'], h['fmt'], h['w'], h['h'], h['swap'], h['mips'])
        im = Image.fromarray(img)
        if a.flipimg: im = im.transpose(Image.FLIP_TOP_BOTTOM)
        im.save(os.path.join(tdir, '%04d.png' % WATER_TEXNUM))
        sw, sh = slot_dims(rom, rows, WATER_TEXNUM)
        slot_of_ord[wo] = WATER_TEXNUM
        # drawn with the room's opaque state like the N64 water; the picture's
        # alpha (~160) is the XBLA shader's blend input, not a cutout
        texinfo[wo] = dict(ord=wo, w=sw, h=sh, alpha=False)
        print('water picture: ordinal', o, '%dx%d' % (h['w'], h['h']), '-> texnum', WATER_TEXNUM, 'tile %dx%d' % (sw, sh))
    print('texture classes: opaque %d, cut-out %d, soft %d' % (
        sum(1 for i in texinfo.values() if not i['alpha']),
        sum(1 for i in texinfo.values() if i['alpha'] and not i.get('soft')),
        sum(1 for i in texinfo.values() if i.get('soft'))))
    clampv = clamp_cutouts(UV, COL, ORD, room, texinfo)
    print('t-clamped cut-outs (ordinal: v shift):', clampv)
    if a.rooms == 'all':
        want = [i for i in range(1, len(seg.rooms) - 1) if seg.rooms[i][0]]
    else:
        want = [int(x) for x in a.rooms.split(',')]
    # one grid over every placed XBLA triangle: an N64 triangle with no XBLA
    # surface near it stays in the converted room (see n64_filter)
    cover = xs.Grid(P[room > 0], cell=512.0, pad=a.n64cover) if a.n64cover > 0 else None
    alpha_of = {o: i['alpha'] for o, i in texinfo.items()}
    placed = np.nonzero((room > 0) & (ORD >= 0))[0]
    DECAL = np.zeros(len(P), bool)
    DECAL[placed] = mark_decals(P[placed], COL[placed], ORD[placed], alpha_of)
    print('decals marked: %d of %d placed tris' % (int(DECAL.sum()), len(placed)))
    print('material-blend (0x1a/0x15) tris: %d of %d placed; by ordinal: %s; ordinal 0: %d of %d'
          % (int(BLEND[placed].sum()), len(placed),
             dict(collections.Counter(ORD[placed][BLEND[placed]].tolist()).most_common(10)),
             int((BLEND[placed] & (ORD[placed] == 0)).sum()), int((ORD[placed] == 0).sum())))
    dg = collections.Counter((int(room[k]), int(ORD[k])) for k in np.nonzero(DECAL)[0])
    print('decal groups (room, ordinal -> slot): ' + ', '.join(
        '%s:%d' % (key, n) for key, n in dg.most_common(8)))
    allT = [t for r in rooms.values() if len(r['T']) for t in [np.asarray(r['T'], float).reshape(-1, 3)]]
    allT = np.concatenate(allT)
    BD, bdinfo = backdrop.classify(P, ORD, (allT[:, 0].min(), allT[:, 2].min()), (allT[:, 0].max(), allT[:, 2].max()))
    print('backdrop: %d tris, ordinals %s (total, outside, past)' % (int(BD.sum()), bdinfo),
          'level x %.0f..%.0f z %.0f..%.0f' % (allT[:, 0].min(), allT[:, 0].max(), allT[:, 2].min(), allT[:, 2].max()))
    if BD.any():
        B = P[BD]; print('backdrop extent min', B.reshape(-1,3).min(0), 'max', B.reshape(-1,3).max(0), 'rooms', dict(collections.Counter(room[BD].tolist())), 'col a', np.unique(COL[BD][:,:,3])[:6])
    repl, report = {}, {}
    for ri in want:
        sel = np.nonzero((room == ri) & (ORD >= 0))[0]
        if not len(sel):
            report[ri] = dict(kept='n64')
            if cover is not None:
                p0, pr0, se0, pos0 = seg.rooms[ri]
                _, kt = n64_filter(inflate(seg.d, pr0), inflate(seg.d, p0), pos0, cover, a.n64cover, a.n64keep)
                print('KEPTROOM', ri, 'uncovered/total', kt)
                if a.hide_backdrop_rooms and kt[1] and kt[0] * 4 >= kt[1] * 3:
                    # Dab roomHidden: a kept N64 room with no XBLA surface near it
                    # is GoldenEye's own backdrop (fog-coloured "sky tear" needles)
                    repl[ri] = (bytes(16), struct.pack('>II', 0xB8000000, 0), None)
                    report[ri] = dict(kept='n64', hidden=kt[1]); print('room', ri, 'HIDDEN (n64 backdrop,', kt, ')')
            continue
        Pk, UVk, Ck, Ok = P[sel], UV[sel], COL[sel].copy(), ORD[sel]
        Pk, UVk, Ck, Ok, Dk = split_fit(Pk, UVk, Ck, Ok, texinfo, flag=DECAL[sel].astype(int) | (BLEND[sel].astype(int) << 1))
        # Dab (ge-bean.md NOTES:9297/11713): the release's look is texel x baked
        # vertex colour, unscaled.  The old N64-mean gain (--n64gain) saturated
        # snow to flat white where it hit its 1.8 clamp (spawn walls, trees).
        gain = color_gain(rooms[ri]['C'], Ck[:, :, :3].reshape(-1, 3)) if a.n64gain else [1.0, 1.0, 1.0]
        fp = fs = None; kp = ks = (0, 0); v64 = b''
        # Dab (gebeanstage.c:3205-3242): a room Bean has geometry in keeps no N64
        # triangle ('dab'); 'cover' is the earlier per-triangle hybrid keep.
        if cover is not None and a.n64keep_mode == 'cover':
            p0, pr0, se0, pos0 = seg.rooms[ri]
            v64 = inflate(seg.d, p0)
            dbg = [] if os.environ.get('XBLA_KEEPDUMP') else None
            fp, kp = n64_filter(inflate(seg.d, pr0), v64, pos0, cover, a.n64cover, a.n64keep, dbg)
            if se0:
                fs, ks = n64_filter(inflate(seg.d, se0), v64, pos0, cover, a.n64cover, a.n64keep, dbg)
            for tx, t in (dbg or []):
                print('KEPTTRI room', ri, 'tex', tx, 'bbox', t.min(0).round().astype(int).tolist(), t.max(0).round().astype(int).tolist())
        vbase = v64 if (fp or fs) else b''
        vtx, dl, st = emit_room(seg, ri, Pk, UVk, Ck, Ok, slot_of_ord, texinfo, gain, a.flipv, fp, vbase, clampv, Dk, set(bdinfo))
        st['n64_kept'] = kp[0] + ks[0]; st['n64_kept_sec'] = ks[0]
        if a.maxverts and st['verts'] > a.maxverts:
            # over the runtime room-buffer budget: keep the N64 room rather than overrun it
            report[ri] = dict(kept='n64', over_budget=st['verts'])
            print('room', ri, 'kept n64: %d verts > --maxverts %d' % (st['verts'], a.maxverts))
            continue
        repl[ri] = (vtx, dl, fs + struct.pack('>II', 0xB8000000, 0) if fs else None)
        st['xbla_tris'] = int(len(sel)); st['n64_tris'] = len(rooms[ri]['T'])
        st['gain'] = ['%.2f' % x for x in gain]
        report[ri] = st
        print('room', ri, st)
    newseg = rebuild(seg, repl)
    bdblob = b''
    for o in bdinfo:
        sel = np.nonzero(BD & (ORD == o))[0]
        ti = texinfo[o]
        if len(sel) and bdblob == b'':
            ctr = ((allT[:, 0].min() + allT[:, 0].max()) / 2, (allT[:, 1].min() + allT[:, 1].max()) / 2, (allT[:, 2].min() + allT[:, 2].max()) / 2)
            bdblob = backdrop.build_blob(P[sel], UV[sel], COL[sel], ti['w'], ti['h'], slot_of_ord[ti['ord']], a.flipv, ctr)
            print('backdrop blob: %d tris, %d bytes, slot %d' % (len(sel), len(bdblob), slot_of_ord[ti['ord']]))
    print('seg bytes: n64 %d -> xbla %d' % (len(seg.d), len(newseg)))
    off, size = man[a.seg]
    pad = (-len(big)) % 16
    out = big + b'\0' * pad
    noff = len(out); out += newseg
    man2 = dict(man); man2[a.seg] = (noff, len(newseg))
    if bdblob:
        out += bytes((-len(out)) % 16)
        man2['xbla-backdrop-%d' % a.stage] = (len(out), len(bdblob)); out += bdblob
    # D909 room marker (XRM1): the PC port's every-room gate (port/src/
    # xblarooms.c) reads this from the pccg sidecar and switches the stage
    # to Dab's XBLA room behaviours.  Fields (little-endian, 16 bytes):
    #   magic "XRM1" | uint32 stage | uint32 N64 room count | float meshdiag
    # meshdiag is the full XBLA mesh's bbox diagonal in file units (water
    # triangles included - a conservative bound over every placed triangle);
    # it feeds the raised far plane (Dab gebeanStageTickFar, x1.05).
    roomcount = len(seg.rooms) - 2          # room_n64(): rooms 1..len-2
    mn, mx = P.min(0), P.max(0)
    meshdiag = float(np.sqrt(np.sum(np.square(mx - mn))))   # bbox diagonal, all cols
    xrm1 = struct.pack('<4sIIf', b'XRM1', a.stage, roomcount, meshdiag)
    out += bytes((-len(out)) % 16)
    man2['xbla-rooms-%d' % a.stage] = (len(out), len(xrm1)); out += xrm1
    print('xbla-rooms marker: stage %d, %d rooms, meshdiag %.0f' % (a.stage, roomcount, meshdiag))
    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, 'pccg.bin'), 'wb').write(out)
    with open(os.path.join(a.out, 'manifest.csv'), 'w', newline='') as f:
        w = csv.writer(f); w.writerow(['name', 'offset', 'size'])
        for k, (o, s) in man2.items(): w.writerow([k, o, s])
    print('tri classes (opaque / cut-out / blended): %d / %d / %d; blended tex-groups %d'
          % tuple(sum(v.get(k, 0) for v in report.values()) for k in ('opq_tris', 'cut_tris', 'blend_tris', 'blend_tex')))
    print('converted rooms:', sum(1 for v in report.values() if v.get('xbla_tris')),
          'kept n64:', sum(1 for v in report.values() if v.get('kept') == 'n64'),
          'of', len(want), 'wanted; slots used', len(used_ord),
          '; n64 tris kept in converted rooms:', sum(v.get('n64_kept', 0) for v in report.values()))
