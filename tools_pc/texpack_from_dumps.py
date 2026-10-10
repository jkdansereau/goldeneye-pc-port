#!/usr/bin/env python3
"""D615 pack authoring: build a texture pack from a GE_TEXDUMP run.

Usage: python tools_pc/texpack_from_dumps.py <texdump-dir> <pack-dir> [scale] [--nn]

Reads the texnum-named dumps (NNNN.rgba sidecars preferred, NNNN.ppm
fallback; written by the port when GE_TEXDUMP=1; see
port/fast3d/gfx_opengl.cpp) and writes <NNNN>.png replacements into
<pack-dir>, upscaled by <scale> (default 4, power of two).

Upscaling default is Lanczos-3 (separable, 2x steps, pure stdlib):
N64 textures are small (16-64px) and most surfaces are MAGNIFIED on
screen, where a nearest-neighbour upscale of a smooth original shows a
hard Nx pixel grid (the "line artifacts" complaint); smooth resampling
reproduces what GL_LINEAR magnification does, and minifies better (a
mip chain averages more high-frequency content). --nn keeps the classic
blocky HD-pack look.

Sequence-named dumps (tNNN_*.ppm -- C-array assets the texLoad registry
does not cover) are skipped."""
import glob, math, os, re, struct, sys, zlib

def read_ppm(path):
    d = open(path, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    rgb = parts[3]
    assert len(rgb) == w * h * 3, f"{path}: short PPM"
    return w, h, rgb

def read_rgba(path):
    """GE1 sidecar: 'GE1\\nW H\\n' + raw RGBA32 (texdump/NNNN.rgba)."""
    d = open(path, "rb").read()
    nl = d.index(b"\n")
    assert d[:nl] == b"GE1", f"{path}: bad header"
    rest = d[nl + 1:]
    hdr, px = rest.split(b"\n", 1)
    w, h = map(int, hdr.split())
    assert len(px) == w * h * 4, f"{path}: short RGBA"
    return w, h, px

def png_write(path, rgba, w, h):
    raw = b"".join(b"\x00" + bytes(rgba[r * w * 4:(r + 1) * w * 4]) for r in range(h))
    def chunk(t, dat):
        c = struct.pack(">I", len(dat)) + t + dat
        return c + struct.pack(">I", zlib.crc32(t + dat) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6))
                + chunk(b"IEND", b""))

def _sinc(x):
    if x == 0.0:
        return 1.0
    x = math.pi * x
    return math.sin(x) / x

def _lanczos3(x):
    if abs(x) >= 3.0:
        return 0.0
    return _sinc(x) * _sinc(x / 3.0)

def _taps2x(n):
    """Lanczos-3 tap lists for each of the 2n output positions over a
    source of length n (edge-clamped, zero weights dropped)."""
    out = []
    for u in range(2 * n):
        s = (u - 0.5) / 2.0
        k = int(math.floor(s + 0.5))
        tv = []
        for j in range(k - 2, k + 3):
            if 0 <= j < n:
                w = _lanczos3(s - j)
                if w:
                    tv.append((j, w))
        out.append(tv)
    return out

def _step2x(img, w, h, c):
    """One 2x separable Lanczos-3 step; img is flat RGB(A), c channels."""
    th = _taps2x(w)
    tv = _taps2x(h)
    mid = [0.0] * (2 * w * h * c)
    for y in range(h):
        base = y * w
        for u in range(2 * w):
            taps = th[u]
            wsum = 0.0
            for _, wt in taps:
                wsum += wt
            if wsum == 0.0:
                wsum = 1.0
            ob = (y * 2 * w + u) * c
            for ch in range(c):
                acc = 0.0
                for j, wt in taps:
                    acc += wt * img[(base + j) * c + ch]
                mid[ob + ch] = acc / wsum
    big = [0] * (2 * w * 2 * h * c)
    for x in range(2 * w):
        for v in range(2 * h):
            taps = tv[v]
            wsum = 0.0
            for _, wt in taps:
                wsum += wt
            if wsum == 0.0:
                wsum = 1.0
            ob = (v * 2 * w + x) * c
            for ch in range(c):
                acc = 0.0
                for j, wt in taps:
                    acc += wt * mid[(j * 2 * w + x) * c + ch]
                big[ob + ch] = min(255, max(0, int(round(acc / wsum))))
    return big

def _nn_scale(img, w, h, c, scale):
    big = bytearray()
    for y in range(h):
        for x in range(w):
            p = img[(y * w + x) * c:(y * w + x) * c + c]
            for _y in range(scale):
                big += p
    return bytes(big)

def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = [a for a in sys.argv[1:] if a.startswith("--")]
    if len(args) < 2:
        print(__doc__); sys.exit(2)
    srcdir, dstdir = args[0], args[1]
    scale = int(args[2]) if len(args) > 2 else 4
    method = "nn" if "--nn" in flags else "lanczos"
    if scale < 1 or (scale & (scale - 1)):
        print("scale must be a power of two >= 1", file=sys.stderr); sys.exit(2)
    steps = 0
    s = scale
    while s > 1:
        s >>= 1
        steps += 1
    os.makedirs(dstdir, exist_ok=True)
    n = 0
    for path in sorted(glob.glob(os.path.join(srcdir, "[0-9][0-9][0-9][0-9].ppm"))):
        tn = re.match(r"(\d{4})\.ppm$", os.path.basename(path)).group(1)
        # RGBA sidecar (alpha-true) preferred; PPM fallback flattens to A=255
        rgba_path = os.path.join(srcdir, tn + ".rgba")
        if os.path.exists(rgba_path):
            w, h, px = read_rgba(rgba_path)
        else:
            w, h, rgb = read_ppm(path)
            px = bytearray()
            for i in range(w * h):
                px += rgb[i * 3:i * 3 + 3] + b"\xff"
            px = bytes(px)
        c = 4
        if scale == 1 or method == "nn":
            big = _nn_scale(px, w, h, c, scale)
        else:
            big = list(px)
            for _ in range(steps):
                w, h = w * 2, h * 2
                big = _step2x(big, w // 2, h // 2, c)
        png_write(os.path.join(dstdir, f"{tn}.png"), bytes(big), w, h)
        n += 1
    print(f"wrote {n} pack PNGs ({scale}x {method}) to {dstdir}")

if __name__ == "__main__":
    main()
