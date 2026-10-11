"""Census pass: free texture-table slots (opaque dummies only), plus the
slot dummy size helper the emit uses."""
import csv, os, re, struct, sys, zlib
from .seg import Seg, inflate, read_manifest


class DimCache:
    def __init__(s, rom, il):
        s.rom = open(rom, 'rb').read()
        s.rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(il) if l.strip()]
        s.c = {}

    def __call__(s, t):
        if t not in s.c:
            off, _ = s.rows[t]; b = s.rom[off:off + 64]
            if (b[0] >> 6) & 1:
                fmt = b[1]; ncol = b[2] + 1; pal = ncol * 2 if fmt >= 9 else 0
                s.c[t] = (b[3 + pal], b[4 + pal])
            else:
                v = (b[1] << 16) | (b[2] << 8) | b[3]
                s.c[t] = ((v >> 12) & 0xFF, (v >> 4) & 0xFF)
        return s.c[t]


# ------------------------------------------------------------------ census
_TEXHDR_PATCH = None

def _patch_texheader(rom, rows):
    """Point tools_pc/texheader.load at this run's rom/rows so texdecode works
    without a repo-root data/ dir (a stray one shadows the game's data dir)."""
    global _TEXHDR_PATCH
    if _TEXHDR_PATCH is not None:
        return
    # one extra level of pardir vs the pre-split single-file tool: this module
    # sits in tools_pc/xbla/xbla_rooms/, the target is tools_pc/ (texheader).
    sys.path.insert(0, os.path.normpath(os.path.join(
        os.path.dirname(os.path.abspath(__file__)), os.pardir, os.pardir)))
    import texheader
    texheader.load = lambda region='sidecar': (rom, rows)
    _TEXHDR_PATCH = (rom, rows)

def dl_texnums(raw):
    """Texnums of every 0xC0 (texture) command in a raw DL; a raw scan, so
    operand words that merely START with 0xC0 may false-positive -- conservative
    for slot selection (they only shrink the free set)."""
    out = set()
    for k in range(0, len(raw) // 8):
        w0 = struct.unpack_from('>I', raw, 8 * k)[0]
        if w0 >> 24 == 0xC0:
            out.add(struct.unpack_from('>I', raw, 8 * k + 4)[0])
    return out


def slot_dummy_ok(rom, row, row_table, t):
    """The pack replacement takes over the upload, but the dummy's N64 format
    still steers the Fix-1 transparency rules (port/fast3d/gfx_pc.cpp):
    I/IA dummies rebuild alpha from the pack image's luminance (dark art ->
    holes), and a CI dummy with a transparent palette entry used by its texels
    (or an RGBA dummy with any alpha < 255) forces a vanilla fallback.  A slot
    is safe only if its dummy decodes fully opaque.  Non-zlib dummies decode
    via tools_pc/texdecode (lookup codecs); zlib dummies via plain zlib for
    the trivial formats; anything else is rejected."""
    off, _ = row
    blob = rom[off:off + max(8, row[1])]
    if len(blob) < 4:
        return False
    if (blob[0] >> 6) & 1:                       # zlib header
        fmt = blob[1]; ncol = blob[2] + 1
        if 9 <= fmt <= 12:                        # CI24/CI16/CI8/CI4: 16-bit palettes
            p = 3 + ncol * 2
            pal = blob[3:p]
            return bool(pal) and all((pal[k] << 8 | pal[k + 1]) & 0x3C00
                                     for k in range(0, len(pal) - 1, 2))
        if fmt in (4, 5, 6, 7, 8):               # IA16/IA8/IA4/I8/I4: alpha = luminance
            return False
        try:
            px = zlib.decompress(blob[5:])
        except zlib.error:
            return False
        if fmt == 0:                              # RGBA32: byte 3 of every texel is A
            return all(px[k] == 255 for k in range(3, min(len(px), blob[3] * blob[4] * 4), 4))
        if fmt == 2 or fmt == 3:                 # RGB24/RGB15: no alpha channel
            return True
        return False
    try:                                          # non-zlib: lookup codecs via texdecode
        import texheader, texdecode
        _patch_texheader(rom, row_table)
        _, imgs = texdecode.decode(t, 'sidecar', max_lods=1)
    except Exception:
        return False
    if not imgs:
        return False
    im = imgs[0]
    if im.get('rows') is None:
        return False
    px = [p for r in im['rows'] for p in r]
    f = im['format']
    if 9 <= f <= 12:                              # CI: palette alpha nibble (0xABGR)
        return bool(px) and all((p >> 10) & 0xF for p in px)
    if f == 1:                                    # RGBA16: 5551
        return bool(px) and all(p & 1 for p in px)
    if f == 0:                                    # RGBA32
        return bool(px) and all((p >> 24) & 0xFF == 255 for p in px)
    if f in (2, 3):                               # RGB24/RGB15: no alpha
        return True
    return False


def slot_dims(rom, rows, t):
    """(w, h) of table texture t as the game uploads it -- the tile size the
    renderer divides s/t by (port/fast3d/gfx_pc.cpp: u / tex_width)."""
    off, _ = rows[t]
    b = rom[off:off + 1024]
    if (b[0] >> 6) & 1:                          # zlib header: dims follow the palette
        fmt = b[1]; ncol = b[2] + 1; pal = ncol * 2 if fmt >= 9 else 0
        return b[3 + pal], b[4 + pal]
    import texdecode
    _patch_texheader(rom, rows)
    _, imgs = texdecode.decode(t, 'sidecar', max_lods=1)
    return len(imgs[0]['rows'][0]), len(imgs[0]['rows'])


def cmd_census(a):
    man = read_manifest(os.path.join(a.pccg, 'manifest.csv'))
    big = open(os.path.join(a.pccg, 'pccg.bin'), 'rb').read()
    # Slots are served per-level (<pack>/textures/<stage>/), so texnums used by
    # OTHER levels are harmless (no flat file -> they keep the vanilla dummy).
    # Only the converted level's own references (its bg DLs + the models it
    # loads, from the per-level GE_TEXNUMDUMP log) must be excluded.
    per_level = {}
    for name in sorted(man):
        if not name.startswith('bg/'):
            continue
        off, size = man[name]
        seg = Seg(big[off:off + size])
        used = set()
        for p, pr, se in [(x[0], x[1], x[2]) for x in seg.rooms]:
            for o in (pr, se):
                if not o:
                    continue
                if seg.d[o:o + 2] != b'\x11\x72':
                    continue   # zeroed/foreign blob: no DL words
                try:
                    used |= dl_texnums(inflate(seg.d, o))
                except zlib.error as e:
                    print('  census: %s blob @%x skipped (%s)' % (name, o, e))
        per_level[name] = used
    level_refs = set(per_level.get(a.keep, set()))
    models = set()
    if a.texnumd:
        for line in open(a.texnumd, errors='ignore'):
            m = re.search(r'tn=(\d+)', line)
            if m:
                models.add(int(m.group(1)))
    level_refs |= models
    rows = [tuple(int(x) for x in l.split(',')[:2]) for l in open(a.imagelist) if l.strip()]
    table = len(rows)
    rom = open(a.rom, 'rb').read()
    free = []
    for t in range(table):
        off, _ = rows[t]
        if off <= 0 or t in level_refs or not slot_dummy_ok(rom, rows[t], rows, t):
            continue
        free.append(t)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(['slot'])
        for t in free:
            w.writerow([t])
    print('table entries', table, 'level refs (bg+models)', len(level_refs), 'free slots', len(free))
