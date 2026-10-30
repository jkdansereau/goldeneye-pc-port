#!/usr/bin/env python3
"""gehd_build.py — turn the join table (tools_pc/texpack/gehd_join.csv) into a
mods/gehd/textures/ pack folder the port can load.

Layout written:
    <game>/mods/gehd/textures/<NNNN>.png              flat (stage blank)
    <game>/mods/gehd/textures/<stage>/<NNNN>.png      per-level override
                                                       (stage = 2-digit level)

Safety:
  * Never writes into an existing pack folder by accident: if
    <game>/mods/gehd/textures already exists and is non-empty, the build is
    refused. Without --force (and with the folder empty or absent) an
    existing file is left as-is and listed; --force means "overwrite", and
    replaces every file the join names.
  * Hacks/ pack images are never emitted (a model-pack domain, not vanilla
    texnums).
  * A join row whose source PNG is missing from the pack is skipped + listed.
  * D630: images over --maxdim (default 2048; 0 = copy as-is) are halved to
    fit on copy (pack_cap.py) -- the port's first-use decode cost is the PNG
    inflate, and its loader would halve a 4096^2 image to 2048 anyway.

The GoldenEye-007-HD pack is third-party (intermissionfb, fonts by
GhostlyDark) and is only ever copied into a local mods/ dir — it is never
committed to the repo tree.

Fill layer (D1204, ROADMAP "HD coverage for textures the community pack does
not cover", route (a)): --fill <dir> takes an upscale.py output (<texnum>.png)
and copies, as flat <NNNN>.png, every texture number the community pack has
no flat image for. Community art always wins (a fill file never replaces one,
--force or not). --fill-nearest <file> lists texture numbers (one per line or
comma-separated, ranges a-b; e.g. the HUD) taken instead as a 4x nearest-
neighbour copy of --fill-vanilla <dir> (the tex_export.py originals), so 2D
art keeps its pixels rather than the model's look.

Usage:
    python gehd_build.py --game <gamedir> [--packroot <packdir>]
                         [--join <join.csv>] [--maxdim N] [--force] [--dry-run]
                         [--fill <upscaledir> [--fill-nearest <list> --fill-vanilla <dir>]]
    <gamedir>   a built game dir (data/ under it), e.g. .../build-pc
    <packdir>   the unpacked GoldenEye-007-HD pack root (the dir holding
                Areas/ Effects/ Objects/ UI/); or set GE_TEXPACK_SRC
    <join.csv>  defaults to <repo>/tools_pc/texpack/gehd_join.csv
"""
import os, sys, csv, argparse, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pack_cap import cap_file, DEFAULT_MAXDIM  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# No machine-specific default: the pack lives outside the repo (it is
# third-party art). Pass --packroot, or set GE_TEXPACK_SRC.
DEFAULT_PACKROOT = os.environ.get("GE_TEXPACK_SRC", "")
DEFAULT_JOIN = os.path.join(REPO, "tools_pc", "texpack", "gehd_join.csv")
PACKNAME = "gehd"


def parse_texnum_list(path):
    out = set()
    for line in open(path, encoding="utf-8"):
        line = line.split("#", 1)[0]
        for part in line.replace(",", " ").split():
            if "-" in part:
                lo, hi = (int(x) for x in part.split("-", 1))
                out.update(range(min(lo, hi), max(lo, hi) + 1))
            else:
                out.add(int(part))
    return out


def fill_layer(a, dest_root, community_flat):
    """D1204: copy <texnum>.png from a.fill for every texnum without a
    community flat image; a.fill_nearest texnums come from a 4x nearest copy
    of the original instead. Never replaces a community file."""
    from PIL import Image
    nearest = parse_texnum_list(a.fill_nearest) if a.fill_nearest else set()
    written = kept = near = skipped_cov = 0
    for fn in sorted(os.listdir(a.fill)):
        stem, ext = os.path.splitext(fn)
        if ext.lower() != ".png" or not stem.isdigit():
            continue
        tn = int(stem)
        if tn in community_flat:
            skipped_cov += 1
            continue
        dst = os.path.join(dest_root, "%04d.png" % tn)
        if os.path.isfile(dst) and not a.force:
            kept += 1
            continue
        os.makedirs(dest_root, exist_ok=True)
        if tn in nearest:
            src = os.path.join(a.fill_vanilla, fn)
            if not os.path.isfile(src):
                src = os.path.join(a.fill_vanilla, "%04d.png" % tn)
            if os.path.isfile(src):
                im = Image.open(src)
                im.resize((im.width * 4, im.height * 4), Image.NEAREST).save(dst)
                near += 1
                written += 1
                continue
        cap_file(os.path.join(a.fill, fn), dst, a.maxdim)
        written += 1
    print("fill: %s -> %d PNGs (%d nearest-neighbour), %d texnums already have community art, "
          "%d existing fill files kept" % (a.fill, written, near, skipped_cov, kept))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, help="target game dir (data/ under it)")
    ap.add_argument("--packroot", default=DEFAULT_PACKROOT)
    ap.add_argument("--join", default=DEFAULT_JOIN)
    ap.add_argument("--extra", default=None,
                    help="optional extra join csv (gehd_join_extra.csv): rows with "
                         "confidence=auto are applied; confidence=needs-pick rows only "
                         "when listed in --picks")
    ap.add_argument("--picks", default=None,
                    help="csv with a pack_relpath column (optional texnum column "
                         "overrides the proposed one) marking needs-pick --extra rows "
                         "the maintainer approved")
    ap.add_argument("--force", action="store_true",
                    help="proceed even if the pack folder already exists")
    ap.add_argument("--dry-run", action="store_true", help="report, copy nothing")
    ap.add_argument("--maxdim", type=int, default=DEFAULT_MAXDIM,
                    help="halve images larger than this on copy (0 = no cap; D630)")
    ap.add_argument("--fp", nargs="*", default=["UI/Letters"],
                    help="pack sub-folders copied under <pack>/fp/ with their emulator "
                         "names, for fingerprint lookup of textures without a texture "
                         "number (D637; default: the font, UI/Letters). Pass --fp with "
                         "no folders to skip.")
    ap.add_argument("--fill", default=None,
                    help="D1204: upscale.py output dir; fills texnums with no community flat image")
    ap.add_argument("--fill-nearest", default=None,
                    help="D1204: file of texnums (e.g. HUD) filled as a 4x nearest copy of --fill-vanilla")
    ap.add_argument("--fill-vanilla", default=None,
                    help="D1204: tex_export.py originals (<texnum>.png), for --fill-nearest")
    a = ap.parse_args()
    if a.fill_nearest and not a.fill_vanilla:
        ap.error("--fill-nearest needs --fill-vanilla (the originals to scale)")
    if not a.packroot:
        ap.error("--packroot (or GE_TEXPACK_SRC) is required: the pack root "
                 "holding Areas/ Effects/ Objects/ UI/")

    rows = list(csv.DictReader(open(a.join, newline="")))
    n_extra = 0
    if a.extra:
        picks = {}
        if a.picks:
            for p in csv.DictReader(open(a.picks, newline="")):
                picks[p["pack_relpath"]] = (p.get("texnum") or "").strip()
        taken = {((r.get("stage") or "").strip(), int(r["texnum"])) for r in rows}
        for r in csv.DictReader(open(a.extra, newline="")):
            conf = r.get("confidence", "")
            if conf == "needs-pick":
                if r["pack_relpath"] not in picks:
                    continue
                if picks[r["pack_relpath"]]:
                    r = dict(r, texnum=picks[r["pack_relpath"]])
            elif conf != "auto":
                continue
            key = ((r.get("stage") or "").strip(), int(r["texnum"]))
            if key in taken:
                continue  # exact-CRC joins win; one source per (stage, texnum)
            taken.add(key)
            rows.append(r)
            n_extra += 1
        print("extra: %s (+%d rows applied)" % (a.extra, n_extra))
    dest_root = os.path.join(a.game, "mods", PACKNAME, "textures")

    # --- refuse to overwrite an existing pack folder without --force
    existing = []
    if os.path.isdir(dest_root):
        existing = [f for f in os.listdir(dest_root)
                    if f.endswith(".png") or os.path.isdir(os.path.join(dest_root, f))]
    if existing and not a.force:
        print("refusing: pack folder already exists and is non-empty: %s" % dest_root)
        print("  %d existing entries (sample: %s)" %
              (len(existing), ", ".join(sorted(existing)[:8])))
        print("  re-run with --force to add/merge into it")
        return 2

    # --- partition the join rows
    flat, override, skipped_hacks, missing = [], [], [], []
    for r in rows:
        rel = r["pack_relpath"]
        tn = int(r["texnum"])
        stage = (r.get("stage") or "").strip()
        src = os.path.join(a.packroot, rel.replace("/", os.sep))
        if not os.path.isfile(src):
            missing.append(rel)
            continue
        if rel.startswith("Hacks/") or rel.startswith("Hacks\\"):
            skipped_hacks.append(rel)
            continue
        sub = stage if stage else ""
        dst = os.path.join(dest_root, sub, "%04d.png" % tn)
        (override if sub else flat).append((src, dst, tn, stage, r.get("method", "")))

    # --- report
    print("join: %s (%d rows)" % (a.join, len(rows)))
    print("pack: %s" % a.packroot)
    print("dest: %s" % dest_root)
    print("  flat (global)  : %d" % len(flat))
    print("  per-level      : %d  (in %d level dirs)"
          % (len(override), len({o[3] for o in override})))
    print("  skipped Hacks  : %d" % len(skipped_hacks))
    print("  missing source : %d" % len(missing))
    if missing:
        print("  missing sources (first 10):")
        for m in missing[:10]:
            print("    %s" % m)

    # per-level scope check: no two sources for the same (stage,texnum)
    per = collections.defaultdict(list)
    for src, dst, tn, stage, _ in flat + override:
        per[(stage, tn)].append(src)
    dups = {k: v for k, v in per.items() if len(v) > 1}
    if dups:
        print("WARNING: %d (stage,texnum) scopes with >1 source (join should have "
              "resolved these):" % len(dups))
        for (stage, tn), v in list(sorted(dups.items()))[:15]:
            print("  stage=%-4s tn=%-5d %s" % (stage or "flat", tn,
                                               ", ".join(os.path.basename(x) for x in v)))

    if a.dry_run:
        print("dry-run: nothing written")
        return 0

    # --- write
    written, capped, skipped_existing = 0, 0, []
    for src, dst, tn, stage, method in flat + override:
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.isfile(dst):
            if not a.force:
                skipped_existing.append(dst)
                continue
        src_wh, dst_wh = cap_file(src, dst, a.maxdim)
        capped += src_wh != dst_wh
        written += 1
    print("wrote %d PNGs into %s (%d capped at %d)" % (written, dest_root, capped, a.maxdim))

    # --- D637: fingerprint-keyed files (names kept), e.g. the font
    fp_written = 0
    for folder in a.fp:
        src_dir = os.path.join(a.packroot, folder.replace("/", os.sep))
        for dp, _d, files in os.walk(src_dir):
            for fn in files:
                if not (fn.upper().startswith("GOLDENEYE#") and fn.lower().endswith(".png")):
                    continue
                rel = os.path.relpath(os.path.join(dp, fn), a.packroot)
                dst = os.path.join(dest_root, "fp", rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if os.path.isfile(dst) and not a.force:
                    continue
                cap_file(os.path.join(dp, fn), dst, a.maxdim)
                fp_written += 1
    if a.fp:
        print("wrote %d fingerprint-named PNGs under %s (from %s)"
              % (fp_written, os.path.join(dest_root, "fp"), ", ".join(a.fp)))
    # --- D1204: fill layer under the community art
    if a.fill:
        fill_layer(a, dest_root, {tn for _s, _d, tn, _st, _m in flat})

    if skipped_existing:
        print("left %d existing files untouched (re-run --force to replace):"
              % len(skipped_existing))
        for d in skipped_existing[:10]:
            print("  %s" % d)
    return 0


if __name__ == "__main__":
    sys.exit(main())
