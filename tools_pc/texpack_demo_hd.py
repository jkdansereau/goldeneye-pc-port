#!/usr/bin/env python3
"""D535 demo: show what an *authored* HD pack looks like vs the vanilla
upscale placeholder.

Usage: python tools_pc/texpack_demo_hd.py <texdump-dir> <pack-dir> <hd-texnums...>

Writes a complete pack: every texnum gets the 4x Lanczos vanilla upscale
(pipeline parity), EXCEPT the listed <hd-texnums>, which instead get a
procedurally-AUTHORED 1024x1024 texture: the smooth 32x upscale base with
genuine added detail (panel seams, rivets, grain, ambient occlusion,
scratches) composited on top -- stdlib only, seeded, deterministic. This is
a stand-in for hand-drawn HD art (a rice/dabs-style pack): the point is
that the *look* comes from authored pixels, not from the port.
The port side is unchanged and already accepts arbitrary real HD PNGs of
the same names."""
import importlib.util, os, random, sys

def load_mod(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m

def read_rgba(path):
    d = open(path, "rb").read()
    nl = d.index(b"\n")
    rest = d[nl + 1:]
    hdr, px = rest.split(b"\n", 1)
    w, h = map(int, hdr.split())
    return w, h, px

def hd_art(base_px, w, h, seed):
    """Authored 1024x1024 texture from a small base: 32x Lanczos base +
    panel seams, rivets, grain, AO, scratches. Returns flat RGBA list."""
    conv = load_mod("tfd", os.path.join(os.path.dirname(__file__),
                                        "texpack_from_dumps.py"))
    N = 1024
    img = list(base_px)
    cw, ch = w, h
    for _ in range(5):            # 32 -> 1024 (five 2x steps)
        img = conv._step2x(img, cw, ch, 4)
        cw, ch = cw * 2, ch * 2
    rnd = random.Random(seed)
    out = [int(v) for v in img]
    assert len(out) == N * N * 4

    def blend(x, y, r, g, b, a):
        """a in 0..1"""
        i = ((y * N + x) * 4)
        out[i]     = int(out[i] * (1 - a) + r * a)
        out[i + 1] = int(out[i + 1] * (1 - a) + g * a)
        out[i + 2] = int(out[i + 2] * (1 - a) + b * a)

    # 1) grain: +-5 levels per texel (luminance-consistent: same offset on
    #    RGB, alpha untouched)
    for i in range(0, len(out) - 1, 4):
        g = rnd.randint(-5, 5)
        out[i]     = max(0, min(255, out[i] + g))
        out[i + 1] = max(0, min(255, out[i + 1] + g))
        out[i + 2] = max(0, min(255, out[i + 2] + g))

    # 2) panel seams: a 4x4 grid of 256px panels; 3px dark seam + 1px light
    #    highlight just inside, with 2px AO falloff on each side
    PANEL = N // 4
    for k in (1, 2, 3):
        p = k * PANEL
        for fixed in (p,):
            # vertical seam at x=fixed (all y) + horizontal seam at y=fixed (all x)
            for off, a in ((-2, 0.18), (-1, 0.55), (0, 0.55), (1, 0.55), (2, 0.25)):
                col = (20, 20, 22) if a > 0.3 else ((235, 235, 235) if off == 2 else (0, 0, 0))
                aa = 0.25 if (a > 0.3 and off == 2) else a
                for t in range(N):
                    x, y = fixed + off, t
                    if 0 <= x < N and 0 <= y < N:
                        blend(x, y, col[0], col[1], col[2], aa)
                    x, y = t, fixed + off
                    if 0 <= x < N and 0 <= y < N:
                        blend(x, y, col[0], col[1], col[2], aa)

    # 3) rivets at the seam intersections
    for ix in (PANEL, 2 * PANEL, 3 * PANEL):
        for iy in (PANEL, 2 * PANEL, 3 * PANEL):
            for dy in range(-5, 6):
                for dx in range(-5, 6):
                    d2 = dx * dx + dy * dy
                    if d2 > 25:
                        continue
                    x, y = ix + dx, iy + dy
                    if not (0 <= x < N and 0 <= y < N):
                        continue
                    if d2 > 16:
                        blend(x, y, 0, 0, 0, 0.25)          # dark rim
                    elif d2 > 9:
                        blend(x, y, 170, 170, 175, 0.6)     # body
                    else:
                        blend(x, y, 245, 245, 245, 0.7)     # highlight

    # 4) scratches: a few long 1px streaks
    for _ in range(24):
        x = rnd.randrange(N); y = rnd.randrange(N)
        ang = rnd.choice((0, 1, 2, 3))
        ln = rnd.randrange(40, 160)
        light = rnd.random() < 0.5
        col = (250, 250, 250) if light else (30, 30, 32)
        for s in range(ln):
            if ang == 0: xx, yy = x + s, y
            elif ang == 1: xx, yy = x, y + s
            elif ang == 2: xx, yy = x + s, y + s
            else: xx, yy = x - s, y + s
            if 0 <= xx < N and 0 <= yy < N:
                blend(xx, yy, col[0], col[1], col[2], 0.35)

    return bytes(out), N, N

def main():
    if len(sys.argv) < 4:
        print(__doc__); sys.exit(2)
    srcdir, dstdir, hds = sys.argv[1], sys.argv[2], sys.argv[3:]
    hd_set = set(hds)
    conv = load_mod("tfd", os.path.join(os.path.dirname(__file__),
                                        "texpack_from_dumps.py"))
    os.makedirs(dstdir, exist_ok=True)
    n = nhd = 0
    import glob, re
    for path in sorted(glob.glob(os.path.join(srcdir, "[0-9][0-9][0-9][0-9].ppm"))):
        tn = re.match(r"(\d{4})\.ppm$", os.path.basename(path)).group(1)
        rgba_path = os.path.join(srcdir, tn + ".rgba")
        if not os.path.exists(rgba_path):
            continue
        w, h, px = read_rgba(rgba_path)
        if tn in hd_set:
            big, bw, bh = hd_art(px, w, h, seed=0x5E + int(tn))
            conv.png_write(os.path.join(dstdir, f"{tn}.png"), big, bw, bh)
            nhd += 1
        else:
            big = list(px)
            cw, ch = w, h
            for _ in range(2):        # 4x lanczos
                big = conv._step2x(big, cw, ch, 4)
                cw, ch = cw * 2, ch * 2
            conv.png_write(os.path.join(dstdir, f"{tn}.png"), bytes(big), cw, ch)
        n += 1
    print(f"wrote {n} pack PNGs ({nhd} HD-authored at 1024x1024) to {dstdir}")

if __name__ == "__main__":
    main()
