#!/usr/bin/env python3
"""tex_export.py — export every game texture as a PNG named by texture
number, for texture-pack authors (ROADMAP #100; authoring guide:
docs/dev/TEXPACK-AUTHORING.md).

Decodes each vanilla texture straight out of the ROM (zlib-CI via
rice_dumper, non-CI via rice_nonci — the same decoders
content_scorer.render_texnum uses) and writes

    DIR/NNNN.png    4-digit zero-padded texture number

The filename the loader matches is the decimal texture number, so the
files can be edited/upscaled and dropped straight into a pack folder
(`data/texpacks/<name>/`, plus optional `<stage>/` override subdirs).

Entries with no pixel data (ROM-stub texnums, e.g. 2084 / 2698 in U)
render to None: they are skipped and reported as stubs, not errors.

Usage:
    python tools_pc/texpack/tex_export.py --out DIR
        [--region ntsc-final]
        [--texnums 100-200,287]     # subset: comma list of texnums/ranges
        [--index]                   # also write DIR/index.csv
                                    #   (texnum, format, size, width, height)

Needs data/ge007.<region>.z64 + imagelist relative to the repo root
(tree hygiene: no machine paths; the ROM is local, gitignored).
"""
import argparse
import csv
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
sys.path.insert(0, os.path.join(ROOT, "tools_pc", "texpack"))

import texheader                                   # noqa: E402
from content_scorer import render_texnum           # noqa: E402
from PIL import Image                              # noqa: E402


def parse_texnums(spec, limit):
    """'100-200,287' -> sorted, in-range texnums (0 <= tn < limit)."""
    out = set()
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            a, b = (int(x) for x in part.split("-", 1))
            if a > b:
                a, b = b, a
            out.update(range(a, b + 1))
        else:
            out.add(int(part))
    return sorted(t for t in out if 0 <= t < limit)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True,
                    help="output directory (created if missing)")
    ap.add_argument("--region", default="ntsc-final",
                    help="ROM/imagelist region (default: ntsc-final)")
    ap.add_argument("--texnums", default=None,
                    help="comma list of texnums and ranges, e.g. 100-200,287; "
                         "default: every entry in the image list")
    ap.add_argument("--index", action="store_true",
                    help="also write DIR/index.csv (texnum, format, size, "
                         "width, height)")
    a = ap.parse_args()

    rom, rows = texheader.load(a.region)
    limit = len(rows)
    parsed = parse_texnums(a.texnums, 1 << 20) if a.texnums else None
    tns = parsed if parsed is not None else list(range(limit))
    tns = [t for t in tns if t < limit]
    if parsed is not None:
        dropped = [t for t in parsed if t >= limit]
        if dropped:
            print("warning: %d texnum(s) outside the %d-entry image list "
                  "skipped (first: %s)"
                  % (len(dropped), limit,
                     ", ".join(str(t) for t in dropped[:8])))
    os.makedirs(a.out, exist_ok=True)

    written = failed = 0
    stubs = []
    idx_rows = []
    for tn in tns:
        off, size = rows[tn]
        fmt = ""
        if size >= 4:
            fmt = texheader.parse(rom[off:off + 5]).get("format_name", "")
        w = h = ""
        try:
            px = render_texnum(rom, rows, tn)
        except Exception as e:  # decode blew up: count it, keep going
            failed += 1
            print("FAILED texnum %d: %s: %s" % (tn, type(e).__name__, e))
            continue
        if px is None:
            stubs.append(tn)
        else:
            Image.fromarray(px, "RGBA").save(
                os.path.join(a.out, "%04d.png" % tn))
            w, h = px.shape[1], px.shape[0]
            written += 1
        idx_rows.append([tn, fmt, size, w, h])

    print("tex_export: %d written, %d stubs (no pixel data), %d failed "
          "-> %s" % (written, len(stubs), failed, a.out))
    if stubs:
        print("stubs: %s" % ", ".join(str(t) for t in stubs))
    if a.index:
        p = os.path.join(a.out, "index.csv")
        with open(p, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["texnum", "format", "size", "width", "height"])
            w.writerows(idx_rows)
        print("wrote %s" % p)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
