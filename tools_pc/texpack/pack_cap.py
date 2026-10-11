#!/usr/bin/env python3
"""pack_cap.py — cap texture-pack PNGs at a maximum dimension, offline (D630).

The port decodes pack PNGs synchronously on first use; a 4096^2 PNG costs
~0.3-0.9 s to inflate even though the loader then halves it to its 2048
decode cap (GE_TEXPACK_MAXDIM, port/src/texpack.c). Capping the files
themselves removes that cost at the source: the runtime cap becomes a no-op
and the inflate is ~4x smaller per halving.

Downscaling halves repeatedly (aspect kept, power-of-two art stays
power-of-two) with Pillow's LANCZOS resample, alpha premultiplied so a
cutout's transparent texels don't bleed into its edge. 2048 is still a
32-64x linear upscale of the N64 sources.

Usage:
    python pack_cap.py <packdir> [--maxdim 2048] [--dry-run]
        caps every <NNNN>.png under <packdir> (and its <stage>/ override
        dirs) in place. The pack is local, rebuildable data (gehd_build.py
        re-copies from the pack root), never repo content.

gehd_build.py calls cap_file() on each copy (--maxdim there).
"""
import os, sys, argparse

DEFAULT_MAXDIM = 2048


def capped_size(w, h, maxdim):
    """(w, h) halved until both fit maxdim; maxdim <= 0 means no cap."""
    if maxdim <= 0:
        return w, h
    while w > maxdim or h > maxdim:
        w, h = max(1, w // 2), max(1, h // 2)
    return w, h


def cap_file(src, dst, maxdim=DEFAULT_MAXDIM):
    """Write src to dst capped at maxdim. Returns (src_wh, dst_wh); a file
    that already fits is copied byte-for-byte (src == dst: left untouched)."""
    from PIL import Image   # only needed when something is actually resized
    with Image.open(src) as im:
        w, h = im.size
        nw, nh = capped_size(w, h, maxdim)
        if (nw, nh) == (w, h):
            if os.path.abspath(src) != os.path.abspath(dst):
                import shutil
                shutil.copyfile(src, dst)
            return (w, h), (w, h)
        has_alpha = im.mode in ("RGBA", "LA", "PA") or "transparency" in im.info
        im = im.convert("RGBA" if has_alpha else "RGB")
        if has_alpha:
            out = im.convert("RGBa").resize((nw, nh), Image.LANCZOS).convert("RGBA")
        else:
            out = im.resize((nw, nh), Image.LANCZOS)
    tmp = dst + ".tmp.png"
    out.save(tmp, compress_level=6)
    os.replace(tmp, dst)
    return (w, h), (nw, nh)


def iter_pack_pngs(packdir):
    for dirpath, _dirs, files in os.walk(packdir):
        for f in sorted(files):
            stem, ext = os.path.splitext(f)
            if ext.lower() == ".png" and stem.isdigit():
                yield os.path.join(dirpath, f)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("packdir")
    ap.add_argument("--maxdim", type=int, default=DEFAULT_MAXDIM)
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    if not os.path.isdir(a.packdir):
        ap.error("not a directory: %s" % a.packdir)

    from PIL import Image
    n = capped = 0
    before = after = 0
    for p in iter_pack_pngs(a.packdir):
        n += 1
        with Image.open(p) as im:
            w, h = im.size
        nw, nh = capped_size(w, h, a.maxdim)
        before += w * h * 4
        after += nw * nh * 4
        if (nw, nh) == (w, h):
            continue
        capped += 1
        print("%s  %dx%d -> %dx%d" % (os.path.relpath(p, a.packdir), w, h, nw, nh))
        if not a.dry_run:
            cap_file(p, p, a.maxdim)
    print("%d PNGs, %d %s; decoded footprint %.0f -> %.0f MiB"
          % (n, capped, "to cap (dry run)" if a.dry_run else "capped",
             before / 2**20, after / 2**20))
    return 0


if __name__ == "__main__":
    sys.exit(main())
