"""D617: non-CI (RGBA/IA/I) rice-key dumper for GoldenEye 007 texture packs.

Companion to rice_dumper.py (stage 1 = zlib CI, ROM formats 9-12). GE's
zlib path is paletted-16-bit only (all 1744 zlib entries in the ROM are
formats 9-12); every non-CI texture (ROM formats 0-8: RGBA32/RGBA16/RGB24/
RGB15/IA16/IA8/IA4/I8/I4) travels the NON-ZLIB bitstream path
(texInflateNonZlib, src/game/image.c): a 3-byte per-image header
f(4) w(8) h(8) compmethod(4) + a compmethod-specific bitstream
(uncompressed / huffman / rle, each with optional lookup table, blur, or
1-bit alpha grab), decoded into the 8-aligned pool layout, optionally
n64-swapped (odd rows) when the texture carries explicit LODs.

This module ports that pipeline verbatim to Python (N64-domain bytes: no
PORT_PIXEL16 byte-swap — the pack's RiceCRC32 is computed over the bytes the
RSP reads on the N64) and emits the same CSV shape as rice_dumper.py so
rice_pack_import.py can join on the pack key
``GOLDENEYE#crc#fmt#siz`` (pack fmt/siz = GLideN64 G_IM_FMT/G_IM_SIZ, from
g_TexFormatGbiMappings / g_TexFormatDepths):

    ROM fmt 0 RGBA32 -> (0,3)   1 RGBA16 -> (0,2)   2 RGB24 -> (0,3)
    3 RGB15  -> (0,2)   4 IA16 -> (3,2)   5 IA8 -> (3,1)
    6 IA4    -> (3,0)   7 I8   -> (4,1)   8 I4  -> (4,0)

Usage:
    python rice_nonci.py <rom.z64> <imagelist.u.csv> <out.csv>

The output rows carry an empty palcrc (non-CI has no palette) and the pack
fmt/siz in the fmt/siz columns; the 3-field key crc#fmt#siz is the join key
(no palette disambiguation, as for non-CI pack entries).

Ground truth: src/game/image.c (texInflateNonZlib, texReadUncompressed,
texInflateHuffman, texInflateRle, texBuildLookup, texInflateLookup
[FromBuffer], texBlur, texChannelsToPixels, texSwapAltRowBytes, the
g_TexFormat* tables) + src/game/image_bank.c (texReadBits, LSB-first).
"""

import csv
import sys

from rice_dumper import rice_hq


# --- format tables, verbatim from src/game/image.c (g_TexFormat*) --------
# index = ROM TEXFORMAT value 0..12
TEX_NUM_CHANNELS = [4, 3, 3, 3, 2, 2, 1, 1, 1, 1, 1, 1, 1]
TEX_HAS_1BIT_ALPHA = [0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0]
TEX_CHANNEL_SIZES = [0x100, 0x20, 0x100, 0x20, 0x100, 0x10, 8, 0x100,
                     0x10, 0x100, 0x10, 0x100, 0x10]
TEX_BITS_PER_PIXEL = [0x20, 0x10, 0x18, 0xF, 0x10, 8, 4, 8, 4,
                      0x10, 0x10, 0x10, 0x10]
# g_TexFormatGbiMappings: G_IM_FMT_RGBA=0, IA=3, I=4, CI=2
TEX_GBI_FMT = [0, 0, 0, 0, 3, 3, 3, 4, 4, 2, 2, 2, 2]
# g_TexFormatDepths: G_IM_SIZ 0=4b 1=8b 2=16b 3=32b
TEX_GBI_SIZ = [3, 2, 3, 2, 2, 1, 0, 1, 0, 1, 0, 1, 0]

# compression methods (TEXCOMPMETHOD_*)
CM_UNCOMPRESSED0 = 0
CM_UNCOMPRESSED1 = 1
CM_HUFFMAN = 2
CM_HUFFMANPERHCHANNEL = 3
CM_RLE = 4
CM_LOOKUP = 5
CM_HUFFMANLOOKUP = 6
CM_RLELOOKUP = 7
CM_HUFFMANBLUR = 8
CM_RLEBLUR = 9


class BitReader:
    """texReadBits / texSetBitstring (image_bank.c): LSB-first, bytes
    accumulated little-endian into a 32-bit word, fields taken from the
    least significant side."""

    def __init__(self, data):
        self.buf = data
        self.pos = 0
        self.acc = 0
        self.bcnt = 0

    def read(self, n):
        if n == 0:
            return 0
        while self.bcnt < n:
            if self.pos >= len(self.buf):
                return 0  # out of data: match the (absent) bounds check
            self.acc = (self.buf[self.pos] | (self.acc << 8)) & 0xFFFFFFFF
            self.pos += 1
            self.bcnt += 8
        self.bcnt -= n
        return (self.acc >> self.bcnt) & ((1 << n) - 1)

    @property
    def bits_left_aligned(self):
        return self.bcnt == 0


# --- the non-zlib decoders ------------------------------------------------

def tex_read_uncompressed(br, width, height, fmt):
    """texReadUncompressed: row-aligned pixel reads straight off the
    bitstream (N64-domain values)."""
    out = bytearray()
    if fmt == 0:      # RGBA32: two 16-bit halves, high first
        aw = (width + 3) & 0xFFC
        for _y in range(height):
            row = bytearray(aw * 4)
            for x in range(width):
                px = (br.read(16) << 16) | br.read(16)
                row[4*x:4*x+4] = px.to_bytes(4, 'little')
            out += row
        return bytes(out)
    if fmt == 2:      # RGB24: 24-bit value + 0xff alpha
        aw = (width + 3) & 0xFFC
        for _y in range(height):
            row = bytearray(aw * 4)
            for x in range(width):
                px = (br.read(24) << 8) | 0xFF
                row[4*x:4*x+4] = px.to_bytes(4, 'little')
            out += row
        return bytes(out)
    if fmt in (1, 4, 3):  # RGBA16 / IA16: 16-bit; RGB15: 15-bit <<1 | 1
        aw = (width + 3) & 0xFFC
        for _y in range(height):
            row = bytearray(aw * 2)
            for x in range(width):
                v = br.read(15) << 1 | 1 if fmt == 3 else br.read(16)
                row[2*x:2*x+2] = v.to_bytes(2, 'little')
            out += row
        return bytes(out)
    if fmt in (5, 7):  # IA8 / I8: 8-bit
        aw = (width + 7) & 0xFF8
        for _y in range(height):
            out += bytes(br.read(8) for _ in range(width))
            out += bytes(aw - width)
        return bytes(out)
    if fmt in (6, 8):  # IA4 / I4: packed 4-bit, 2 pixels per byte
        aw = ((width + 15) & 0xFF0) >> 1
        for _y in range(height):
            out += bytes(br.read(8) for _ in range((width + 1) // 2))
            out += bytes(aw - (width + 1) // 2)
        return bytes(out)
    raise ValueError(f'uncompressed: bad format {fmt}')


def tex_inflate_huffman(br, numiterations, chansize):
    """texInflateHuffman: a chan-size-byte frequency table builds a
    Huffman tree; numiterations symbols are then read off the bitstream
    by walking the tree. Returns a list of sample values (bytes when
    chansize <= 256, 16-bit values otherwise)."""
    # C: `u16 frequencies[2048]` -- zero-padded stack array; only the first
    # chansize entries are read from the bitstream. The free-node scan in the
    # tree-build walks the whole 2048, so the padding matters. Ported
    # VERBATIM from the verified reference (tools_pc/texdecode.py,
    # D236 pass 24), quirk included: the `f2 < f1` test routes the first-seen
    # value into minfreq2, so minindex1 is not guaranteed to hold the
    # smallest frequency. The ROM's encoder used exactly this tie-breaking, so
    # the tree (and therefore the code lengths) must be reproduced exactly --
    # a "clean" two-smallest would build a different, incompatible tree.
    NB = 2048
    MIN = 9999
    freq = [0] * NB
    for i in range(chansize):
        freq[i] = br.read(8)
    # nodes[i] = [left, right]; -1 = uninitialised, <10000 = child node
    # index, >=10000 = leaf (value + 10000)
    nodes = [[-1, -1] for _ in range(NB)]

    def two_smallest():
        f1 = f2 = MIN
        i1 = i2 = -1
        for i in range(chansize):
            if freq[i] < f1:
                if f2 < f1:
                    f1, i1 = freq[i], i
                else:
                    f2, i2 = freq[i], i
            elif freq[i] < f2:
                f2, i2 = freq[i], i
        return f1, i1, f2, i2

    f1, i1, f2, i2 = two_smallest()
    rootindex = 0
    while not (f1 == MIN or f2 == MIN):
        s = freq[i1] + freq[i2] or 1
        freq[i1] = MIN
        freq[i2] = MIN
        if nodes[i1][0] < 0 and nodes[i1][1] < 0:
            nodes[i1][0] = i1 + 10000
            rootindex = i1
            freq[i1] = s
            nodes[i1][1] = (i2 + 10000) if (nodes[i2][0] < 0 and nodes[i2][1] < 0) else i2
        elif nodes[i2][0] < 0 and nodes[i2][1] < 0:
            nodes[i2][0] = i2 + 10000
            rootindex = i2
            freq[i2] = s
            nodes[i2][1] = (i1 + 10000) if (nodes[i1][0] < 0 and nodes[i1][1] < 0) else i1
        else:
            # C's scan is unbounded (walks into stack garbage); bound it so a
            # non-deterministic entry raises instead of corrupting, matching
            # the verified reference which never overruns for real textures.
            ri = 0
            while (ri < NB and (nodes[ri][0] >= 0 or nodes[ri][1] >= 0
                                or freq[ri] < MIN)):
                ri += 1
            if ri >= NB:
                raise RuntimeError('huffman: no free node')
            rootindex = ri
            freq[ri] = s
            nodes[ri][0] = i1
            nodes[ri][1] = i2
        f1, i1, f2, i2 = two_smallest()

    out = []
    for _ in range(numiterations):
        idx = rootindex
        while idx < 10000:
            idx = nodes[idx][br.read(1)]
        out.append(idx - 10000)
    return out


def tex_inflate_rle(br, blockstotal):
    """texInflateRle: 3+3+4 bit header (backtrack/runlen/block sizes)
    then literal (0) / run (1) directives; every run is followed by a
    forced literal block. Values are bytes when blocksize <= 8 else 16-bit."""
    bt = br.read(3)
    rl = br.read(3)
    bs = br.read(4)
    cost = bt + rl + bs + 1
    fudge = 0
    while cost > 0:
        cost -= bs + 1
        fudge += 1
    wide = bs > 8
    out = []
    guard = blockstotal * 4 + 64  # malformed stream: stop, don't hang
    while len(out) < blockstotal and guard > 0:
        guard -= 1
        if br.read(1) == 0:
            out.append(br.read(bs))
        else:
            start = len(out) - br.read(bt) - 1
            run = br.read(rl) + fudge
            for k in range(run):
                j = start + k
                out.append(out[j] if 0 <= j < len(out) else 0)
            out.append(br.read(bs))  # forced trailing literal
    return out[:blockstotal]


def tex_build_lookup(br, bitsperpixel):
    """texBuildLookup: 11-bit count + that many colours of bitsperpixel
    bits (16-bit colours for bpps <= 16, 32-bit up to 24, else a 24-bit
    high half + low remainder)."""
    nc = br.read(11)
    cols = []
    for _ in range(nc):
        if bitsperpixel <= 16:
            cols.append(br.read(bitsperpixel))
        elif bitsperpixel <= 24:
            cols.append(br.read(bitsperpixel))
        else:
            cols.append((br.read(24) << 8) | br.read(bitsperpixel - 24))
    return nc, cols


def _get_bit_size(decimal):
    """texGetBitSize: number of bits needed for values < decimal."""
    c = 0
    decimal -= 1
    while decimal > 0:
        decimal >>= 1
        c += 1
    return c


def tex_inflate_lookup_from_buffer(src, width, height, lookup, numcolours, fmt,
                                   wide_idx=None):
    """texInflateLookupFromBuffer: map per-pixel index samples (bytes when
    numcolours <= 256 else 16-bit) through the lookup colour table into the
    pool layout (N64-domain values)."""
    if wide_idx is None:
        wide_idx = numcolours > 256

    def idx(i):
        # C reads src8[x] with no bounds check (x+1 even beyond width); the
        # verified reference decoder (tools_pc/texdecode.py) clamps OOB
        # indices to colour 0, which is what the N64 read lands on in the
        # zeroed scratch region.
        nidx = len(src) // (2 if wide_idx else 1)
        i = i if i < nidx else nidx - 1
        return src[i] if not wide_idx else (src[i * 2] | (src[i * 2 + 1] << 8))

    def col(v):
        # The lookup table (texBuildLookup) is already built at the exact
        # per-format bit width (32 for RGBA32, 24 for RGB24, 16 for the
        # 16-bit formats, 8 for I8/IA8, 4 for I4/IA4). Return the full value
        # -- the C reads lookup32 for 32/24-bit formats and lookup16 for the
        # rest, so no per-width mask is needed here. (An old & 0xFFFF
        # truncated RGBA32 entries to 16 bits and zeroed R/G -- the
        # decode-oracle 'different-content' fault on the last remaining
        # texnum.) OOB table reads give 0 (zeroed buffer in the C).
        return lookup[v] if v < len(lookup) else 0

    out = bytearray()
    if fmt in (0, 2):  # RGBA32 / RGB24
        aw = (width + 3) & 0xFFC
        for _y in range(height):
            row = bytearray(aw * 4)
            for x in range(width):
                v = col(idx(_y * width + x))
                if fmt == 2:
                    v = (v << 8) | 0xFF
                row[4*x:4*x+4] = v.to_bytes(4, 'little')
            out += row
        return bytes(out)
    if fmt in (1, 4, 3):  # RGBA16 / IA16 / RGB15
        aw = (width + 3) & 0xFFC
        for _y in range(height):
            row = bytearray(aw * 2)
            for x in range(width):
                v = col(idx(_y * width + x))
                if fmt == 3:
                    v = (v << 1) | 1
                row[2*x:2*x+2] = v.to_bytes(2, 'little')
            out += row
        return bytes(out)
    if fmt in (5, 7):  # IA8 / I8: C stores the low byte of the 16-bit colour
        aw = (width + 7) & 0xFF8
        for _y in range(height):
            out += bytes(col(idx(_y * width + x)) for x in range(width))
            out += bytes(aw - width)
        return bytes(out)
    if fmt in (6, 8):  # IA4 / I4: high nibble first, 16-bit table entries
        aw = ((width + 15) & 0xFF0) >> 1
        for _y in range(height):
            for x in range(0, width, 2):
                hi = col(idx(_y * width + x)) << 4          # C: lookup16[i] << 4
                lo = col(idx(_y * width + x + 1)) if x + 1 < width else 0
                out.append((hi | lo) & 0xFF)
            out += bytes(aw - (width + 1) // 2)
        return bytes(out)
    raise ValueError(f'lookup: bad format {fmt}')


def cdiv(a, b):
    """C-style truncating division (the s32 / in texBlur)."""
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


def tex_blur(pixels, width, height, method, chansize):
    """texBlur, in place on the channel-plane buffer (width x
    NumChannels*height, channel-major rows)."""
    for y in range(height):
        for x in range(width):
            cur = pixels[y * width + x] + chansize * 2
            left = pixels[y * width + x - 1] if x > 0 else 0
            above = pixels[(y - 1) * width + x] if y > 0 else 0
            al = pixels[(y - 1) * width + x - 1] if (x > 0 and y > 0) else 0
            if method == 0:
                v = cur + left
            elif method == 1:
                v = cur + above
            elif method == 2:
                v = cur + al
            elif method == 3:
                v = cur + (left + above - al)
            elif method == 4:
                v = cur + (cdiv(above - al, 2) + left)   # C truncating /2
            elif method == 5:
                v = cur + (cdiv(left - al, 2) + above)
            elif method == 6:
                v = cur + ((left + above) // 2)
            else:
                v = pixels[y * width + x]
            pixels[y * width + x] = v % chansize


def tex_channels_to_pixels(scratch, width, height, fmt):
    """texChannelsToPixels: interleave the channel planes in scratch into
    the pool pixel layout (N64-domain values)."""
    mult = width * height
    out = bytearray()
    if fmt == 0:  # RGBA32: r<<24|g<<16|b<<8|a
        aw = (width + 3) & 0xFFC
        for y in range(height):
            row = bytearray(aw * 4)
            for x in range(width):
                pos = y * width + x  # C: continuous pixel index, not x
                v = (scratch[pos] << 24 | scratch[mult + pos] << 16
                     | scratch[2 * mult + pos] << 8 | scratch[3 * mult + pos])
                row[4*x:4*x+4] = v.to_bytes(4, 'little')
            out += row
        return bytes(out)
    if fmt == 2:  # RGB24: r<<24|g<<16|b<<8|0xff
        aw = (width + 3) & 0xFFC
        for y in range(height):
            row = bytearray(aw * 4)
            for x in range(width):
                pos = y * width + x  # C: continuous pixel index, not x
                v = (scratch[pos] << 24 | scratch[mult + pos] << 16
                     | scratch[2 * mult + pos] << 8 | 0xFF)
                row[4*x:4*x+4] = v.to_bytes(4, 'little')
            out += row
        return bytes(out)
    if fmt == 1:  # RGBA16 5551: r<<11|g<<6|b<<1|a (a = alpha bit plane)
        aw = (width + 3) & 0xFFC
        for y in range(height):
            row = bytearray(aw * 2)
            for x in range(width):
                pos = y * width + x  # C: continuous pixel index, not x
                v = (scratch[pos] << 11 | scratch[mult + pos] << 6
                     | scratch[2 * mult + pos] << 1 | scratch[3 * mult + pos])
                row[2*x:2*x+2] = v.to_bytes(2, 'little')
            out += row
        return bytes(out)
    if fmt == 4:  # IA16: i<<8|a
        aw = (width + 3) & 0xFFC
        for y in range(height):
            row = bytearray(aw * 2)
            for x in range(width):
                pos = y * width + x  # C: continuous pixel index, not x
                v = scratch[pos] << 8 | scratch[mult + pos]
                row[2*x:2*x+2] = v.to_bytes(2, 'little')
            out += row
        return bytes(out)
    if fmt == 3:  # RGB15 5551: r<<11|g<<6|b<<1|1
        aw = (width + 3) & 0xFFC
        for y in range(height):
            row = bytearray(aw * 2)
            for x in range(width):
                pos = y * width + x  # C: continuous pixel index, not x
                v = scratch[pos] << 11 | scratch[mult + pos] << 6 | (
                    scratch[2 * mult + pos] << 1) | 1
                row[2*x:2*x+2] = v.to_bytes(2, 'little')
            out += row
        return bytes(out)
    if fmt == 5:  # IA8: i<<4|a
        aw = (width + 7) & 0xFF8
        for y in range(height):
            base = y * width  # C: continuous pixel index, not x
            out += bytes((scratch[base + x] << 4 | scratch[mult + base + x]) & 0xFF
                         for x in range(width))
            out += bytes(aw - width)
        return bytes(out)
    if fmt == 7:  # I8
        aw = (width + 7) & 0xFF8
        for y in range(height):
            base = y * width  # C: continuous pixel index, not x
            out += bytes(scratch[base + x] & 0xFF for x in range(width))
            out += bytes(aw - width)
        return bytes(out)
    if fmt == 6:  # IA4: (i0<<5|a0<<4|i1<<1|a1); alpha bits from plane 3
        aw = ((width + 15) & 0xFF0) >> 1
        m = mult
        pos = 0  # C: single CONTINUOUS pos across rows (was p=0 per row)
        for y in range(height):
            for x in range(0, width, 2):
                v = (scratch[pos] << 5 | scratch[3 * m + pos] << 4
                     | scratch[pos + 1] << 1 | scratch[3 * m + pos + 1])
                out.append(v & 0xFF)
                pos += 2
            if width & 1:
                pos -= 1  # C: `if (width & 1) pos--;` (verbatim quirk)
            out += bytes(aw - (width + 1) // 2)
        return bytes(out)
    if fmt == 8:  # I4: 2 samples per byte, high nibble first
        aw = ((width + 15) & 0xFF0) >> 1
        pos = 0  # C: single CONTINUOUS pos across rows (was p=0 per row)
        for y in range(height):
            for x in range(0, width, 2):
                v = scratch[pos] << 4 | scratch[pos + 1]
                out.append(v & 0xFF)
                pos += 2
            if width & 1:
                pos -= 1  # C: `if (width & 1) pos--;` (verbatim quirk)
            out += bytes(aw - (width + 1) // 2)
        return bytes(out)
    raise ValueError(f'channels: bad format {fmt}')


def tex_read_alpha_bits(br, count, scratch):
    """texReadAlphaBits into scratch (RGBA16: the 4th plane at 3*w*h)."""
    for i in range(count):
        scratch[3 * count + i] = br.read(1)


# --- per-image decode (texInflateNonZlib, first image) -------------------

def decode_nonci_image(block, ctrl):
    """Decode image 0 of a non-zlib texture block (the byte string after
    the ctrl byte). Returns (fmt, w, h, compmethod, poolbytes) or None if
    the block is not a decodable non-CI image."""
    br = BitReader(block)
    fmt = br.read(4)
    w = br.read(8)
    h = br.read(8)
    cm = br.read(4)
    if fmt > 8 or w == 0 or h == 0 or w * h > 0x2000:
        return None
    if cm > CM_RLEBLUR:
        return None  # default: the game hangs; not a texture we can decode

    nch = TEX_NUM_CHANNELS[fmt]
    chansize = TEX_CHANNEL_SIZES[fmt]
    # 4 planes' worth: channels at [0..nch*wh), 1-bit alpha (RGBA16, IA4)
    # grabbed into the 4th plane slot [3*wh..4*wh) exactly as the C does.
    scratch = bytearray(4 * w * h)
    scratch16 = None

    method = 0
    if cm in (CM_UNCOMPRESSED0, CM_UNCOMPRESSED1):
        pool = tex_read_uncompressed(br, w, h, fmt)
    elif cm in (CM_HUFFMAN, CM_HUFFMANBLUR, CM_HUFFMANPERHCHANNEL):
        if cm == CM_HUFFMANBLUR:
            method = br.read(3)
        if cm == CM_HUFFMANPERHCHANNEL:
            for j in range(nch):
                samples = tex_inflate_huffman(br, w * h, chansize)
                scratch[j * w * h:(j + 1) * w * h] = \
                    bytes(s & 0xFF for s in samples)
        else:
            samples = tex_inflate_huffman(br, nch * w * h, chansize)
            scratch[:len(samples)] = bytes(s & 0xFF for s in samples)
        if cm == CM_HUFFMANBLUR:
            px = list(scratch)
            tex_blur(px, w, nch * h, method, chansize)
            scratch[:] = bytes(p % 256 for p in px)
        if TEX_HAS_1BIT_ALPHA[fmt]:
            tex_read_alpha_bits(br, w * h, scratch)
        pool = _channels(scratch, w, h, fmt)
    elif cm in (CM_RLE, CM_RLEBLUR):
        if cm == CM_RLEBLUR:
            method = br.read(3)
        samples = tex_inflate_rle(br, nch * w * h)
        if cm == CM_RLEBLUR:
            px = (samples + [0] * (nch * w * h - len(samples)))[:nch * w * h]
            tex_blur(px, w, nch * h, method, chansize)
            samples = px
        scratch[:len(samples)] = bytes(s & 0xFF for s in samples)
        if TEX_HAS_1BIT_ALPHA[fmt]:
            tex_read_alpha_bits(br, w * h, scratch)
        pool = _channels(scratch, w, h, fmt)
    elif cm == CM_LOOKUP:
        nc, cols = tex_build_lookup(br, TEX_BITS_PER_PIXEL[fmt])
        pool = _lookup_direct(br, w, h, cols, nc, fmt)
    elif cm in (CM_HUFFMANLOOKUP, CM_RLELOOKUP):
        nc, cols = tex_build_lookup(br, TEX_BITS_PER_PIXEL[fmt])
        if cm == CM_HUFFMANLOOKUP:
            samples = tex_inflate_huffman(br, w * h, nc)
        else:
            samples = tex_inflate_rle(br, w * h)
        # C writes 16-bit sample words when numcolours > 256 (src16 path)
        if nc > 256:
            samples = b''.join(s.to_bytes(2, 'little') for s in samples)
            pool = tex_inflate_lookup_from_buffer(samples, w, h, cols, nc,
                                                  fmt, wide_idx=True)
        else:
            pool = tex_inflate_lookup_from_buffer(samples, w, h, cols, nc,
                                                  fmt)
    else:
        return None
    return fmt, w, h, cm, pool


def _channels(scratch, w, h, fmt):
    return tex_channels_to_pixels(list(scratch), w, h, fmt)


def _lookup_direct(br, w, h, cols, nc, fmt):
    """texInflateLookup: indices read straight off the bitstream."""
    bpc = _get_bit_size(nc)
    samples = [br.read(bpc) for _ in range(w * h)]
    return tex_inflate_lookup_from_buffer(samples, w, h, cols, nc, fmt)


# --- n64 swap (texSwapAltRowBytes), all four widths -----------------------

def n64swap_nonci(data, width, height, fmt):
    """Odd-row pair swaps; 32-bit formats (RGBA32/RGB24) swap 32-bit word
    pairs within 4-word groups, 16/8/4-bit formats swap adjacent 32-bit
    words. Row advance = alignedwidth*4 bytes with the per-format
    alignedwidth (word counts), mirroring texSwapAltRowBytes."""
    if fmt in (0, 2):
        aw = (width + 3) & 0xFFC  # u32 words
        group = 4
    elif fmt in (1, 3, 4):
        aw = ((width + 3) & 0xFFC) >> 1
        group = 2
    elif fmt in (5, 7):
        aw = ((width + 7) & 0xFF8) >> 2
        group = 2
    else:
        aw = ((width + 0xF) & 0xFF0) >> 3
        group = 2
    out = bytearray(data)
    rowbytes = aw * 4
    for y in range(1, height, 2):
        off = y * rowbytes
        if off + rowbytes > len(out):
            break
        words = [int.from_bytes(out[off + x * 4:off + x * 4 + 4], 'little')
                 for x in range(aw)]
        if group == 4:
            for x in range(0, aw, 4):
                words[x], words[x + 2] = words[x + 2], words[x]
                words[x + 1], words[x + 3] = words[x + 3], words[x + 1]
        else:
            for x in range(0, aw, 2):
                words[x], words[x + 1] = words[x + 1], words[x]
        for x in range(aw):
            out[off + x * 4:off + x * 4 + 4] = words[x].to_bytes(4, 'little')
    return bytes(out)


def hash_stride(fmt, width):
    if fmt in (0, 2):
        return ((width + 3) & 0xFFC) * 4
    if fmt in (1, 3, 4):
        return ((width + 3) & 0xFFC) * 2
    if fmt in (5, 7):
        return (width + 7) & 0xFF8
    return ((width + 15) & 0xFF0) >> 1


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(2)
    rompath, listpath, outpath = sys.argv[1:4]
    rom = open(rompath, 'rb').read()
    rows = []
    for line in open(listpath, newline=''):
        p = line.rstrip('\n').split(',')
        if len(p) >= 2 and p[0].isdigit():
            rows.append((int(p[0]), int(p[1])))

    with open(outpath, 'w', newline='') as fh:
        wtr = csv.writer(fh)
        wtr.writerow(['texnum', 'crc', 'fmt', 'siz', 'palcrc', 'w', 'h',
                      'romfmt', 'cm'])
        n = 0
        bad = 0
        for i, (o, s) in enumerate(rows):
            if s < 8 or (rom[o] >> 6) & 1:
                continue  # skip zlib (stage 1) and tiny entries
            try:
                r = decode_nonci_image(rom[o + 1:o + s], rom[o])
            except Exception:
                # C's unbounded free-node scan (texInflateHuffman) or OOB
                # reads run on stack garbage for these entries; not
                # deterministically decodable offline. Skip.
                bad += 1
                continue
            if r is None:
                continue
            fmt, w, h, cm, pool = r
            # D636: the game alt-row-swaps EVERY texture's pool bytes
            # (texSwapAltRowBytes runs on every level of every texture, D149),
            # not only those with explicit LODs. Swapping only the explicit-LOD
            # ones left this census at 17 pack matches; swapping all gives 203,
            # 122/136 agreeing with the independent joins.
            sw = n64swap_nonci(pool, w, h, fmt)
            crc = rice_hq(sw, w, h, TEX_GBI_SIZ[fmt], hash_stride(fmt, w))
            wtr.writerow([i, f'{crc:08x}', TEX_GBI_FMT[fmt],
                          TEX_GBI_SIZ[fmt], '', w, h, fmt, cm])
            n += 1
        print(f'rice_nonci: {n} non-CI keys from {len(rows)} entries '
              f'({bad} undecodable, skipped)')


if __name__ == '__main__':
    main()
