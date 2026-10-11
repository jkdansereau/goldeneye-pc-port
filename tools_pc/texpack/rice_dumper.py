#!/usr/bin/env python3
"""rice_dumper.py — decode the vanilla N64 ROM's zlib-compressed colour-index
textures and emit the "rice" identifiers (GLideN64/RT64 texpack CRC namespace)
that a rice-pack's PNG filenames use.

Output CSV columns:
    texnum      row index in imagelist.u.csv (== the NNNN texpack name)
    crc         8-hex RiceCRC32 (GlideHQ/PD big-endian-word variant) of the
                base image exactly as it sits in RDRAM after decompression:
                8-byte-aligned rows, N64 alt-row-byte swap applied when the
                control byte's lod field is > 0
    fmt         GBI class, 2 = colour-index
    siz         1 = 8-bit indices (RGBA16_CI8/IA16_CI8), 0 = 4-bit (…_CI4)
    palcrc      RiceCRC32 of the palette bytes [first cimax+1 16-bit entries,
                big-endian in the pool]
    w h         base image dimensions

The full pack identifier is  crc#fmt#siz  (3 fields) for the image, or
crc#fmt#siz#palcrc (4 fields) when a palette CRC is included.  Because a
single image CRC is in practice unique per texture, the 3-field key is a safe
join key; see D616.

Usage:
    python rice_dumper.py <rom.z64> <imagelist.u.csv> <out.csv>
"""
import sys, zlib, csv, struct

GCI = {9: 1, 10: 0, 11: 1, 12: 0}  # image.h format id -> (1 = 8-bit idx, 0 = 4-bit idx)


class Bits:
    def __init__(self, buf, pos=0):
        self.buf, self.pos, self.acc, self.nc = buf, pos, 0, 0

    def read(self, n):
        while self.nc < n:
            self.acc = (self.acc << 8) | self.buf[self.pos]
            self.pos += 1
            self.nc += 8
        self.nc -= n
        return (self.acc >> self.nc) & ((1 << n) - 1)


def rdBE32(p):
    return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]


def rice_hq(data, width, height, size, rowstride):
    """RiceCRC32 as implemented by GlideHQ (port/src/texpack.c) / the PD mod
    and matching the GoldenEye-007-HD pack: big-endian 32-bit reads, per-row
    wordHash that carries into the row-end XOR, 4-bit rotate-carry CRC."""
    bpl = ((width << size) + 1) >> 1
    crc = 0
    wordhash = 0
    row = 0
    for counter in range(height - 1, -1, -1):
        for pos in range(bpl - 4, -1, -4):
            wordhash = (pos ^ rdBE32(data[row + pos:row + pos + 4])) & 0xFFFFFFFF
            crc = (wordhash + ((crc << 4) | (crc >> 28))) & 0xFFFFFFFF
        crc = (crc + ((wordhash ^ counter) & 0xFFFFFFFF)) & 0xFFFFFFFF
        row += rowstride
    return crc


def n64swap(data, width, height, depth):
    """port/src/n64stubs.c texSwapAltRowBytes: swap 32-bit words in pairs
    within every odd row; row advance = alignedwidth*4 bytes where
    alignedwidth is the RSP's 8/16-byte tile alignment (NOT the data stride
    for 4-bit textures wider than 16)."""
    if depth == 1:
        alignedwidth = ((width + 7) & 0xFF8) >> 2
    else:
        alignedwidth = ((width + 0xF) & 0xFF0) >> 3
    out = bytearray(data)
    for y in range(1, height, 2):
        off = y * alignedwidth * 4
        if off + alignedwidth * 4 > len(out):
            break
        win = out[off:off + alignedwidth * 4]
        for x in range(0, alignedwidth, 2):
            win[x * 4:x * 4 + 4], win[(x + 1) * 4:(x + 1) * 4 + 4] = \
                win[(x + 1) * 4:(x + 1) * 4 + 4], win[x * 4:x * 4 + 4]
        out[off:off + alignedwidth * 4] = win
    return bytes(out)


def decode_zlib_ci(rom, offset, size):
    """Return (fmt_depth, w, h, nc, palette(list of 16-bit), pool image bytes
    with 8-aligned rows, unswapped) or None if not a zlib CI texture."""
    ctrl = rom[offset]
    if not (ctrl >> 6) & 1:            # bit 6 = iszlib
        return None
    blk = rom[offset + 1:offset + size]
    b = Bits(blk)
    fmt = b.read(8)
    if fmt not in GCI:
        return None
    nc = b.read(8) + 1
    palette = [b.read(16) for _ in range(nc)]
    w = b.read(8)
    h = b.read(8)
    if b.nc & 7:
        b.read(8 - (b.nc & 7))         # byte-align the rarezip payload
    # rarezip: 2-byte header (0x11 0x72) then RAW deflate (no zlib header)
    payload = zlib.decompressobj(-15).decompress(blk[b.pos + 2:])
    depth = GCI[fmt]
    nper = w if depth == 1 else (w + 1) // 2
    stride = (nper + 7) & ~7
    img = bytearray(stride * h)
    for y in range(h):
        img[y * stride:y * stride + nper] = payload[y * nper:(y + 1) * nper]
    return depth, w, h, nc, palette, img, ctrl & 0x3F, fmt in (11, 12)  # lod, pal_is_ia16


def cimax_of(img, w, h, depth, stride):
    """Highest palette index actually referenced by the base image."""
    m = 0
    for y in range(h):
        row = img[y * stride:y * stride + (w if depth == 1 else (w + 1) // 2)]
        if depth == 1:
            m = max(m, *row)
        else:
            for by in row:
                m = max(m, (by >> 4) & 0xF, by & 0xF)
    return m


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(2)
    rompath, listpath, outpath = sys.argv[1:4]
    rom = open(rompath, "rb").read()
    rows = []
    for line in open(listpath, newline=""):
        p = line.rstrip("\n").split(",")
        if len(p) >= 5:
            rows.append((int(p[0]), int(p[1])))

    out = open(outpath, "w", newline="")
    wtr = csv.writer(out)
    wtr.writerow(["texnum", "crc", "fmt", "siz", "palcrc", "w", "h"])
    n = 0
    for i, (o, s) in enumerate(rows):
        if s < 8:
            continue
        d = decode_zlib_ci(rom, o, s)
        if d is None:
            continue
        depth, w, h, nc, palette, img, lod, _pal_ia16 = d
        sw = n64swap(img, w, h, depth) if lod > 0 else bytes(img)
        # hash row stride = the pool row stride (texAlignIndices: 8-aligned)
        stride = ((w if depth == 1 else (w + 1) // 2) + 7) & ~7
        crc = rice_hq(sw, w, h, depth, stride)
        # palette sits in the pool big-endian [hi][lo]; hash first cimax+1 entries
        cimax = cimax_of(sw, w, h, depth, stride)
        palbytes = b"".join(v.to_bytes(2, "big") for v in palette[: cimax + 1])
        palcrc = rice_hq(palbytes, cimax + 1, 1, 2, 512 if depth == 1 else 32)
        wtr.writerow([i, f"{crc:08x}", 2, depth, f"{palcrc:08x}", w, h])
        n += 1
    out.close()
    print(f"{n} zlib-CI textures -> {outpath}")


if __name__ == "__main__":
    main()
