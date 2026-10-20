#!/usr/bin/env python3
"""spotcheck.py - let an LLM agent look at a spot in a level (D1031).

Runs the game headless-ish (a real GL window, short), places the camera
around a target through GE_SHOTLIST (port/src/spotcheck.c), once per variant,
and writes ONE labelled contact sheet (rows = views, columns = variants) plus
a JSON that records every camera line (reproduce a cell with GE_CAMVIEW).

  tools_pc/spotcheck.py --level 34 --target 'gasplant_clear_door' \
      --variant plain: --variant noglass:GE_XBNOGLASSFADE=1

  --level N          the -level_NN number (verify.sh has the name table: facility = 34)
  --target REGEX     case-insensitive match on the prop dump's model name;
  --at x,y,z         ... or a raw world point instead (with --room R if known)
  --pick I --n K     which matching instance(s): the I'th, K of them (default 0, 1)
  --angles A         orbit angles around the target (default 4)
  --dist D1,D2       eye distances in units of the target's radius (default 1.5,3);
                     a value >= 10 is taken as absolute world units
  --elev DEG         eye elevation above the look-at point (default 12)
  --lift F           look-at height above the prop position, in radii (default 0.25)
  --variant n:K=V,.. a column: name, then env settings separated by spaces ('plain:' = none)
  --keep-dump F      reuse a prop dump instead of running the dump pass
  --settle N --start N  frames held per view / frames waited after the level is up (default 8 / 400)
  --size W           contact-sheet cell width in px (default 320)

Output goes under scratch/spot/<name>/ (gitignored): sheet.png, views.json,
<variant>/<view>.png, logs. Run it with the system Python (not the mingw64 PATH).
"""
import argparse, json, math, os, re, shutil, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXE = os.path.join(ROOT, "build-pc", "ge007.x86_64.exe")
LOG = os.path.join(ROOT, "data", "ge007.log")
MINGW = "/c/msys64/mingw64/bin" if os.name != "nt" else r"C:\msys64\mingw64\bin"


def run_game(level, env_extra, tag, outdir, timeout):
    """One game process; fails loudly on rc != 0 or a missing clean quit."""
    env = dict(os.environ)
    env["PATH"] = MINGW + os.pathsep + env.get("PATH", "")
    env["SDL_AUDIODRIVER"] = "dummy"
    env.pop("SDL_VIDEODRIVER", None)
    env.update(env_extra)
    t0 = time.time()
    try:
        p = subprocess.run([EXE, "-level_%s" % level], cwd=ROOT, env=env, timeout=timeout,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired:
        sys.exit("spotcheck: %s: game still running after %ds (timeout) - see %s" % (tag, timeout, LOG))
    dt = time.time() - t0
    log = open(LOG, "rb").read().decode("utf-8", "replace") if os.path.exists(LOG) else ""
    os.makedirs(outdir, exist_ok=True)
    with open(os.path.join(outdir, "run-%s.log" % tag), "w", encoding="utf-8") as f:
        f.write(log)
    if p.returncode != 0:
        sys.exit("spotcheck: %s: game exited rc=%d (rc 3 = no GL; never use SDL_VIDEODRIVER=dummy) - see run-%s.log"
                 % (tag, p.returncode, tag))
    if "video: quit requested" not in log:
        sys.exit("spotcheck: %s: rc 0 but no 'video: quit requested' in the log - not a clean run" % tag)
    return dt, log


def load_dump(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for l in f:
            l = l.strip()
            if l:
                rows.append(json.loads(l))
    return rows


def make_views(args, rows):
    """-> list of dicts {name, eye, at, room, target}"""
    targets = []
    if args.at:
        x, y, z = [float(v) for v in args.at.split(",")]
        r = args.radius
        targets.append({"label": "pt", "pos": (x, y, z), "radius": r, "rooms": [args.room] if args.room is not None else []})
    else:
        rx = re.compile(args.target, re.I)
        hits = [r for r in rows if rx.search(r["model"])]
        if not hits:
            sys.exit("spotcheck: no prop matches /%s/ (dump has %d props)" % (args.target, len(rows)))
        hits = hits[args.pick:args.pick + args.n]
        for h in hits:
            rad = h["radius"] if h["radius"] > 0 else 100.0
            targets.append({"label": "%s_%d" % (h["model"], h["i"]), "pos": tuple(h["pos"]), "radius": rad, "rooms": h["rooms"], "prop": h["i"]})
    dists = [float(d) for d in args.dist.split(",")]
    views = []
    for t in targets:
        r = t["radius"]
        px, py, pz = t["pos"]
        ay = py + args.lift * r
        for d in dists:
            dist = d if d >= 10 else max(d * r, 90.0)
            for a in range(args.angles):
                ang = 2 * math.pi * a / args.angles
                el = math.radians(args.elev)
                ex = px + dist * math.cos(el) * math.sin(ang)
                ez = pz + dist * math.cos(el) * math.cos(ang)
                ey = ay + dist * math.sin(el)
                views.append({"name": "%s_d%d_a%03d" % (t["label"], int(dist), int(360 * a / args.angles)),
                              "eye": [round(ex, 1), round(ey, 1), round(ez, 1)], "at": [round(px, 1), round(ay, 1), round(pz, 1)],
                              "room": t["rooms"][0] if t["rooms"] else -1, "target": t["label"]})
    return views


def contact_sheet(views, variants, outroot, cellw, path):
    from PIL import Image, ImageChops, ImageDraw
    ims = {}
    for v in variants:
        for vw in views:
            p = os.path.join(outroot, v, vw["name"] + ".png")
            ims[(v, vw["name"])] = Image.open(p).convert("RGB") if os.path.exists(p) else None
    first = next((i for i in ims.values() if i), None)
    if not first:
        sys.exit("spotcheck: no screenshots were written")
    cellh = int(cellw * first.height / first.width)
    lab, hdr = 16, 18
    W = len(variants) * cellw
    H = hdr + len(views) * (cellh + lab)
    sheet = Image.new("RGB", (W, H), (24, 24, 24))
    dr = ImageDraw.Draw(sheet)
    for ci, v in enumerate(variants):
        dr.text((ci * cellw + 4, 3), "variant: " + v, fill=(255, 220, 90))
    for ri, vw in enumerate(views):
        y = hdr + ri * (cellh + lab)
        for ci, v in enumerate(variants):
            im = ims[(v, vw["name"])]
            x = ci * cellw
            if im:
                sheet.paste(im.resize((cellw, cellh), Image.LANCZOS), (x, y + lab))
            note = ""
            base = ims[(variants[0], vw["name"])]
            if ci and im and base and im.size == base.size:   # how much this cell differs from the first variant
                st = ImageChops.difference(im, base).convert("L")
                n = sum(1 for px in st.getdata() if px > 8)
                vw.setdefault("diff", {})[v] = round(100.0 * n / (im.width * im.height), 2)
                note = "  diff %.2f%% px" % vw["diff"][v]
            dr.text((x + 4, y + 3), "%s  %s%s" % (vw["name"], v, note), fill=(200, 200, 200))
    sheet.save(path)
    return sheet.size


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--level", required=True)
    ap.add_argument("--target")
    ap.add_argument("--at")
    ap.add_argument("--room", type=int)
    ap.add_argument("--radius", type=float, default=150.0, help="look-at radius for --at")
    ap.add_argument("--pick", type=int, default=0)
    ap.add_argument("--n", type=int, default=1)
    ap.add_argument("--angles", type=int, default=4)
    ap.add_argument("--dist", default="1.5,3")
    ap.add_argument("--elev", type=float, default=12.0)
    ap.add_argument("--lift", type=float, default=0.25)
    ap.add_argument("--variant", action="append", default=[])
    ap.add_argument("--name")
    ap.add_argument("--settle", type=int, default=8)
    ap.add_argument("--start", type=int, default=400, help="rendered frames to wait first (a mission title card is up for ~the first 300)")
    ap.add_argument("--keep-dump")
    ap.add_argument("--size", type=int, default=320)
    ap.add_argument("--timeout", type=int, default=240)
    args = ap.parse_args()
    if not args.target and not args.at:
        ap.error("need --target or --at")
    if not os.path.exists(EXE):
        sys.exit("spotcheck: %s not built" % EXE)

    name = args.name or "L%s_%s" % (args.level, re.sub(r"\W+", "_", args.target or args.at))
    out = os.path.join(ROOT, "scratch", "spot", name)
    os.makedirs(out, exist_ok=True)
    stats = {}

    dump = args.keep_dump or os.path.join(out, "props.jsonl")
    if not args.keep_dump:
        dt, _ = run_game(args.level, {"GE_PROPDUMP": dump, "GE_QUITFRAME": "150"}, "dump", out, args.timeout)
        stats["dump_s"] = round(dt, 1)
    rows = load_dump(dump)

    views = make_views(args, rows)
    listf = os.path.join(out, "views.txt")
    with open(listf, "w") as f:
        for v in views:
            f.write("%s %s,%s\n" % (v["name"], ",".join("%g" % c for c in v["eye"] + v["at"]), v["room"]))

    variants = []
    for spec in (args.variant or ["plain:"]):
        vn, _, envs = spec.partition(":")
        env = {}
        for tok in envs.split():
            k, _, val = tok.partition("=")
            env[k] = val
        variants.append((vn.strip() or "plain", env))
    names = [v[0] for v in variants]
    stats["views"] = len(views)
    for vn, env in variants:
        vd = os.path.join(out, vn)
        shutil.rmtree(vd, ignore_errors=True)
        os.makedirs(vd)
        e = dict(env)
        e.update({"GE_SHOTLIST": listf, "GE_SHOTOUT": vd, "GE_SHOTSETTLE": str(args.settle), "GE_SHOTSTART": str(args.start)})
        dt, log = run_game(args.level, e, vn, out, args.timeout)
        stats["run_s_" + vn] = round(dt, 1)
        miss = [v["name"] for v in views if not os.path.exists(os.path.join(vd, v["name"] + ".png"))]
        if miss:
            sys.exit("spotcheck: variant %s: %d of %d shots missing (%s...) - see run-%s.log" % (vn, len(miss), len(views), miss[0], vn))

    sheet = os.path.join(out, "sheet.png")
    stats["sheet_px"] = contact_sheet(views, names, out, args.size, sheet)
    stats["sheet_kb"] = os.path.getsize(sheet) // 1024
    meta = {"level": args.level, "target": args.target or args.at, "variants": {n: e for n, e in variants}, "stats": stats,
            "views": [dict(v, camview="GE_CAMVIEW=\"%s,0,%d\"" % (",".join("%g" % c for c in v["eye"] + v["at"]), v["room"])) for v in views]}
    with open(os.path.join(out, "views.json"), "w") as f:
        json.dump(meta, f, indent=1)
    print("sheet: %s\nviews: %s\nstats: %s" % (sheet, os.path.join(out, "views.json"), stats))


if __name__ == "__main__":
    main()
