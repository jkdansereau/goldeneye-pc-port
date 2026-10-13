#!/usr/bin/env python3
"""upscale.py - EXPERIMENTAL AI upscale of a tex_export.py PNG set
(authoring guide: docs/dev/TEXPACK-AUTHORING.md, "AI upscale").

Per texture: tile-pad with the opposite edges (textures repeat), bleed RGB
under transparent texels, upscale RGB with --model (any spandrel-loadable
image model), upscale alpha separately (--alpha-model, else bicubic; a
binary-alpha original is thresholded back to 0/255), crop the padding,
recombine, cap the size, write <out>/<texnum>.png and <out>/pack.json.

Usage:
  python upscale.py --in DIR --out DIR --model MODEL.pth
      [--alpha-model A.pth] [--scale-out-max 2048] [--texnums 100-200,287]
      [--fp16] [--tta] [--tile N] [--region ntsc-final] [--name NAME]

Needs torch, spandrel, pillow, numpy. Model weights are not part of the repo.
"""
import argparse
import datetime
import json
import os
import re
import sys
import time

import numpy as np
from PIL import Image


def parse_texnums(spec):
    out = set()
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            a, b = (int(x) for x in part.split("-", 1))
            out.update(range(min(a, b), max(a, b) + 1))
        else:
            out.add(int(part))
    return out


def load_model(path, fp16):
    from spandrel import ModelLoader
    m = ModelLoader().load_from_file(path)
    m.cuda().eval()
    if fp16 and m.supports_half:
        m.half()
    return m


def tiled(m, torch, x, tile, ov=16):
    s = m.scale
    _, c, H, W = x.shape
    out = torch.zeros(1, c, H * s, W * s, device=x.device, dtype=x.dtype)
    for y0 in range(0, H, tile):
        for x0 in range(0, W, tile):
            ya, xa = max(0, y0 - ov), max(0, x0 - ov)
            yb, xb = min(H, y0 + tile + ov), min(W, x0 + tile + ov)
            t = m(x[:, :, ya:yb, xa:xb])
            ys, xs = (y0 - ya) * s, (x0 - xa) * s
            h, w = min(tile, H - y0) * s, min(tile, W - x0) * s
            out[:, :, y0 * s:y0 * s + h, x0 * s:x0 * s + w] = \
                t[:, :, ys:ys + h, xs:xs + w]
    return out


def run_model(m, torch, rgb, fp16, tile, tta=False):
    """rgb: HxWx3 float32 0..1 -> (H*s)x(W*s)x3 float32."""
    x = torch.from_numpy(rgb).permute(2, 0, 1)[None].cuda()
    if fp16 and m.supports_half:
        x = x.half()

    def once(t):
        if tile and max(t.shape[-2:]) > tile:
            return tiled(m, torch, t, tile)
        return m(t)

    with torch.no_grad():
        if tta:
            # x8 self-ensemble: 4 rotations x hflip, inverted and averaged
            acc = None
            for flip in (False, True):
                for k in range(4):
                    t = torch.flip(x, [3]) if flip else x
                    y = once(torch.rot90(t, k, [2, 3]))
                    y = torch.rot90(y, -k, [2, 3])
                    if flip:
                        y = torch.flip(y, [3])
                    y = y.float()
                    acc = y if acc is None else acc + y
            y = acc / 8
        else:
            y = once(x)
    return y.float().clamp(0, 1)[0].permute(1, 2, 0).cpu().numpy()


def bleed(rgb, a):
    """Fill RGB of transparent texels with neighbouring opaque colour
    (iterative dilation) so the model sees no dark halo."""
    known = a > 8
    if known.all() or not known.any():
        return rgb
    rgb = rgb.copy()
    h, w = known.shape
    for _ in range(max(h, w)):
        if known.all():
            break
        acc = np.zeros_like(rgb)
        cnt = np.zeros(known.shape, np.float32)
        kp = np.pad(known, 1)
        rp = np.pad(rgb * known[..., None], ((1, 1), (1, 1), (0, 0)))
        for dy in (0, 1, 2):
            for dx in (0, 1, 2):
                if dy == 1 and dx == 1:
                    continue
                acc += rp[dy:dy + h, dx:dx + w]
                cnt += kp[dy:dy + h, dx:dx + w]
        new = (~known) & (cnt > 0)
        rgb[new] = acc[new] / cnt[new][:, None]
        known = known | new
    return rgb


def process(img, models, a):
    torch = models["torch"]
    arr = np.asarray(img.convert("RGBA"), dtype=np.uint8)
    h, w = arr.shape[:2]
    pad = max(4, max(h, w) // 4)
    p = np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="wrap")
    alpha = p[..., 3]
    has_alpha = bool((arr[..., 3] < 255).any())
    binary = bool(np.isin(arr[..., 3], (0, 255)).all())
    rgb = p[..., :3].astype(np.float32) / 255
    if has_alpha:
        rgb = bleed(rgb, alpha)
    up = run_model(models["rgb"], torch, np.ascontiguousarray(rgb),
                   a.fp16, a.tile, a.tta)
    s = up.shape[0] // p.shape[0]
    if has_alpha:
        size = (up.shape[1], up.shape[0])
        if models["alpha"] is not None:
            a3 = np.repeat(alpha[..., None], 3, 2).astype(np.float32) / 255
            ua = run_model(models["alpha"], torch, np.ascontiguousarray(a3),
                           a.fp16, a.tile, a.tta)[..., 0]
            ua8 = (ua * 255 + 0.5).astype(np.uint8)
            if ua8.shape[0] != size[1]:
                ua8 = np.asarray(Image.fromarray(ua8).resize(size, Image.BICUBIC))
        else:
            ua8 = np.asarray(Image.fromarray(alpha).resize(size, Image.BICUBIC))
        # Clamp to the original's coverage: the models invent faint alpha
        # (noise / halos) where the source texels are fully transparent,
        # which shows in game around 2D sprites. Allow one source texel of
        # growth for edge antialiasing, nothing beyond it.
        cov = np.repeat(np.repeat(alpha > 0, s, 0), s, 1)
        grown = cov.copy()
        for dy in range(-s, s + 1):
            for dx in range(-s, s + 1):
                grown |= np.roll(np.roll(cov, dy, 0), dx, 1)
        ua8 = np.where(grown & (ua8 >= a.alpha_floor), ua8, 0).astype(np.uint8)
        if binary:
            ua8 = np.where(ua8 >= 128, 255, 0).astype(np.uint8)
    else:
        ua8 = np.full(up.shape[:2], 255, np.uint8)
    out = np.dstack([(up * 255 + 0.5).astype(np.uint8), ua8])
    out = out[pad * s:(pad + h) * s, pad * s:(pad + w) * s]
    im = Image.fromarray(out, "RGBA")
    m = max(im.size)
    if m > a.scale_out_max:
        f = a.scale_out_max / m
        im = im.resize((max(1, round(im.width * f)),
                        max(1, round(im.height * f))), Image.LANCZOS)
    return im, has_alpha


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--in", dest="inp", required=True,
                    help="dir of NNNN.png from tex_export.py")
    ap.add_argument("--out", required=True, help="output pack dir")
    ap.add_argument("--model", required=True,
                    help="RGB upscale model file (spandrel)")
    ap.add_argument("--alpha-model", default=None,
                    help="alpha upscale model (default: bicubic)")
    ap.add_argument("--scale-out-max", type=int, default=2048)
    ap.add_argument("--texnums", default=None,
                    help="e.g. 100-200,287 (default: all in --in)")
    ap.add_argument("--model-licence", default="see the model's page",
                    help="licence string recorded in pack.json")
    ap.add_argument("--alpha-licence", default="see the model's page")
    ap.add_argument("--alpha-floor", type=int, default=16,
                    help="upscaled alpha below this becomes 0 (default 16)")
    ap.add_argument("--fp16", action="store_true")
    ap.add_argument("--tta", action="store_true",
                    help="x8 self-ensemble (4 rot x hflip), ~8x slower")
    ap.add_argument("--tile", type=int, default=0,
                    help="tile size in input px (limits VRAM)")
    ap.add_argument("--region", default="ntsc-final",
                    help="recorded in pack.json")
    ap.add_argument("--name", default="ai-upscale-poc")
    a = ap.parse_args()

    import torch
    models = {"torch": torch, "rgb": load_model(a.model, a.fp16),
              "alpha": load_model(a.alpha_model, a.fp16)
              if a.alpha_model else None}
    want = parse_texnums(a.texnums) if a.texnums else None
    files = []
    for f in sorted(os.listdir(a.inp)):
        mt = re.fullmatch(r"(\d+)\.png", f)
        if mt and (want is None or int(mt.group(1)) in want):
            files.append((int(mt.group(1)), f))
    os.makedirs(a.out, exist_ok=True)
    times, skipped = [], []
    for tn, f in files:
        t0 = time.time()
        try:
            im, ha = process(Image.open(os.path.join(a.inp, f)), models, a)
            im.save(os.path.join(a.out, "%04d.png" % tn))
        except Exception as e:
            skipped.append(tn)
            print("SKIP %d: %s: %s" % (tn, type(e).__name__, e))
            continue
        dt = time.time() - t0
        times.append(dt)
        print("%04d -> %dx%d alpha=%s %.2fs" % (tn, im.width, im.height, ha, dt))
    if times:
        print("done: %d ok, %d skipped, avg %.2fs, total %.1fs, "
              "peak VRAM %.0f MiB"
              % (len(times), len(skipped), sum(times) / len(times),
                 sum(times), torch.cuda.max_memory_allocated() / 2**20))
    names = [(os.path.basename(a.model), a.model_licence)]
    if a.alpha_model:
        names.append((os.path.basename(a.alpha_model), a.alpha_licence))
    meta = {"name": a.name, "author": "PC port POC", "licence": "see LEGAL",
            "models": [{"file": n, "licence": lic} for n, lic in names],
            "generated": datetime.date.today().isoformat(),
            "source_region": a.region}
    with open(os.path.join(a.out, "pack.json"), "w") as fh:
        json.dump(meta, fh, indent=2)
    return 1 if skipped and not times else 0


if __name__ == "__main__":
    sys.exit(main())
