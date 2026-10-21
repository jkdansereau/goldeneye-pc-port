#!/usr/bin/env python3
"""spotcheck.py - let an LLM agent look at a spot in a level (D1031, D1044).

Runs the game headless-ish (a real GL window, short), places the camera
around a target through GE_SHOTLIST (port/src/spotcheck.c), once per variant,
and writes ONE labelled contact sheet (rows = views, columns = variants) plus
a JSON that records every camera line (reproduce a cell with GE_CAMVIEW).

  tools_pc/spotcheck.py --level 34 --target 'gasplant_clear_door' \
      --variant plain: --variant noglass:GE_XBNOGLASSFADE=1

  --level N          the -level_NN number (verify.sh has the name table: facility = 34, dam = 33)
  --target REGEX     case-insensitive match on the prop dump's model name;
  --at x,y,z         ... or a raw world point instead (with --room R if known)
  --pick I --n K     which matching instance(s): the I'th, K of them (default 0, 1)
  --angles A         views per distance (default 4)
  --dist D1,D2       eye distances in units of the target's radius (default 1.5,3);
                     a value >= 10 is taken as absolute world units
  --elev DEG         eye elevation above the look-at point for the raised eyes (default 12)
  --lift F           look-at height above the prop position, in radii (default 0.25)
  --orbit            the old fixed orbit: no scouting, every eye as computed (D1031 behaviour)
  --variant n:K=V,.. a column: name, then env settings separated by spaces ('plain:' = none)
  --keep-dump F      reuse a prop dump instead of running the dump pass
  --settle N         frames held per view (default 8)
  --start N          frames to wait AFTER gameplay begins (default 60); the game itself
                     says when gameplay begins (g_CameraMode = first person), so a long
                     intro (Dam) needs nothing here. The attract and the intro camera are
                     skipped by input (fire held from the first read, then released);
                     --keep-intro leaves them in (checking intro behaviour). --start-abs N: old behaviour, N frames
                     after the level is up, intro or not.
  --size W           contact-sheet cell width in px (default 320)
  --ini K=V          set a ge007.ini key for the runs (restored after), e.g. Video.FovScale=150

Auto-pick (default for --target / --at): many candidate eyes are generated around
the target (angles x distances x two heights), the game rejects eyes with no floor
tile under them (outdoors over nothing, off the map) and reports whether the target
prop was ON SCREEN; the wrapper drops blank / one-colour frames and frames where a
chr target did not draw, ranks the rest (floor in the target's room first) and keeps
--angles per distance, spread around the target. More candidate rounds if short.

  --edge             sweep the target off the left and right screen edges from the best eye
                     in fine steps (--edge-range 30:100, --edge-step 1) and say at which
                     step it is fully gone and whether it slides out or pops. Needs a chr
                     target (a second, background-only pass hides it). Writes edge_*.png strips.
  --hud              no target: a plain gameplay screenshot per variant (the player's own
                     camera) and a HUD-corner crop sheet (ammo counter etc.); --fire holds
                     fire from the start (skips the intro, shows the ammo count change)

Output goes under scratch/spot/<name>/ (gitignored): sheet.png, views.json,
<variant>/<view>.png, logs. Run it with the system Python (not the mingw64 PATH).
"""
import argparse, json, math, os, re, shutil, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXE = os.path.join(ROOT, "build-pc", "ge007.x86_64.exe")
LOG = os.path.join(ROOT, "data", "ge007.log")
INI = os.path.join(ROOT, "data", "ge007.ini")
MINGW = "/c/msys64/mingw64/bin" if os.name != "nt" else r"C:\msys64\mingw64\bin"
LEVEL_WAIT = {"33": 2000}   # ticks to wait for gameplay with the intro kept; others 1500 (Dam began at ~1130)
SNAP = 160.0          # standing eye height above the floor tile (world units)


def mostly_black(shotdir):
    """True when most shots in shotdir are pure black (a flaky capture: the GL read-back of a frame that
    never drew; seen on ~1 run in 4 with the window up). Samples up to 8 files."""
    from PIL import Image
    fs = sorted(f for f in os.listdir(shotdir) if f.endswith(".png"))
    if not fs:
        return False
    pick = fs[::max(1, len(fs) // 8)][:8]
    dark = 0
    for f in pick:
        im = Image.open(os.path.join(shotdir, f)).convert("L").resize((32, 24))
        if max(im.tobytes()) < 4:
            dark += 1
    return dark * 2 > len(pick)


def run_game(level, env_extra, tag, outdir, timeout, shotdir=None):
    """run_game_once, retried (up to 2x) while the shots in shotdir come out black."""
    for attempt in range(3):
        r = run_game_once(level, env_extra, tag, outdir, timeout)
        if not shotdir or not mostly_black(shotdir):
            return r
        print("spotcheck: %s: black shots (flaky capture), rerun %d" % (tag, attempt + 1))
    sys.exit("spotcheck: %s: shots stay black after 3 runs - see %s" % (tag, outdir))


def run_game_once(level, env_extra, tag, outdir, timeout):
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


class IniOverride:
    """Set ge007.ini keys for the duration of the runs and put the file back."""

    def __init__(self, specs):
        self.specs = specs
        self.saved = None

    def __enter__(self):
        if not self.specs:
            return self
        self.saved = open(INI, "rb").read()
        text = self.saved.decode("utf-8", "replace")
        for spec in self.specs:
            key, _, val = spec.partition("=")
            sec, _, name = key.partition(".")
            pat = re.compile(r"(?mi)^(\[%s\][^\[]*?^)%s\s*=.*$" % (re.escape(sec), re.escape(name)), re.S)
            if pat.search(text):
                text = pat.sub(lambda m: m.group(1) + "%s = %s" % (name, val), text, count=1)
            else:
                sm = re.search(r"(?mi)^\[%s\][^\n]*\n" % re.escape(sec), text)
                if not sm:
                    sys.exit("spotcheck: --ini %s: no [%s] section in ge007.ini" % (spec, sec))
                text = text[:sm.end()] + "%s = %s\n" % (name, val) + text[sm.end():]
        open(INI, "wb").write(text.encode("utf-8"))
        return self

    def __exit__(self, *a):
        if self.saved is not None:
            open(INI, "wb").write(self.saved)


def load_jsonl(path):
    rows = []
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for l in f:
                l = l.strip()
                if l:
                    rows.append(json.loads(l))
    return rows


def parse_targets(args, rows):
    targets = []
    if args.at:
        x, y, z = [float(v) for v in args.at.split(",")]
        targets.append({"label": "pt", "pos": (x, y, z), "radius": args.radius, "rooms": [args.room] if args.room is not None else [],
                        "prop": -1, "type": "at"})
    else:
        rx = re.compile(args.target, re.I)
        hits = [r for r in rows if rx.search(r["model"])]
        if not hits:
            sys.exit("spotcheck: no prop matches /%s/ (dump has %d props)" % (args.target, len(rows)))
        for h in hits[args.pick:args.pick + args.n]:
            rad = h["radius"] if h["radius"] > 0 else 100.0
            targets.append({"label": "%s_%d" % (h["model"], h["i"]), "pos": tuple(h["pos"]), "radius": rad, "rooms": h["rooms"],
                            "prop": h["i"], "type": h["type"]})
    return targets


def candidates(args, targets, rnd):
    """Round `rnd` of candidate eyes: angle offset, heights and distances shift each round."""
    dists = [float(d) for d in args.dist.split(",")]
    nang = max(16, args.angles * 4)
    views = []
    for t in targets:
        r = t["radius"]
        px, py, pz = t["pos"]
        ay = py + args.lift * r
        for d in dists:
            dist = d if d >= 10 else max(d * r, 90.0)
            dist *= (1.0, 0.7, 1.35)[rnd % 3]
            for a in range(nang):
                ang = 2 * math.pi * (a + 0.5 * (rnd % 2) + 0.25 * rnd) / nang
                for hk in ("snap", "raised"):
                    el = math.radians(args.elev)
                    ex = px + dist * math.cos(el) * math.sin(ang)
                    ez = pz + dist * math.cos(el) * math.cos(ang)
                    ey = ay + dist * math.sin(el)
                    views.append({"name": "%s_r%d_d%d_a%03d_%s" % (t["label"], rnd, int(dist), int(math.degrees(ang)) % 360, hk[0]),
                                  "eye": [round(ex, 1), round(ey, 1), round(ez, 1)], "at": [round(px, 1), round(ay, 1), round(pz, 1)],
                                  "room": t["rooms"][0] if t["rooms"] else -1, "target": t["label"], "prop": t["prop"],
                                  "snap": SNAP if hk == "snap" else 0.0, "dist": dist, "ang": math.degrees(ang) % 360.0,
                                  "dkey": d, "type": t["type"], "rooms": t["rooms"]})
    return views


def write_list(path, views):
    with open(path, "w") as f:
        for v in views:
            f.write("%s %s,%d,%d,%g\n" % (v["name"], ",".join("%g" % c for c in v["eye"] + v["at"]), v["room"], v.get("prop", -1), v.get("snap", 0)))


def image_stats(path):
    """-> (blank, modal_share) from a quick quantised histogram; PIL is optional-free here."""
    from PIL import Image
    im = Image.open(path).convert("RGB").resize((96, 54), Image.BILINEAR)
    cnt = {}
    raw = im.tobytes()
    for i in range(0, len(raw), 3):
        k = (raw[i] >> 4, raw[i + 1] >> 4, raw[i + 2] >> 4)
        cnt[k] = cnt.get(k, 0) + 1
    # a bin and its neighbours' worth: merge the 3x3x3 neighbourhood of the top bin
    top = max(cnt, key=cnt.get)
    share = sum(c for k, c in cnt.items() if all(abs(k[i] - top[i]) <= 1 for i in range(3))) / float(96 * 54)
    return share >= 0.88, share


def angdiff(a, b):
    d = abs(a - b) % 360.0
    return min(d, 360.0 - d)


def scout(args, level, out, targets, listf, env_base, stats):
    """Pick good eyes: floor under them, target drawn, not a blank frame."""
    want = args.angles
    chosen = []
    allgood = []
    rounds = 0
    for rnd in range(3):
        cands = candidates(args, targets, rnd)
        sd = os.path.join(out, "scout%d" % rnd)
        shutil.rmtree(sd, ignore_errors=True)
        os.makedirs(sd)
        info = os.path.join(out, "scout%d.jsonl" % rnd)
        if os.path.exists(info):
            os.remove(info)
        write_list(listf, cands)
        e = dict(env_base)
        e.update({"GE_SHOTLIST": listf, "GE_SHOTOUT": sd, "GE_SHOTINFO": info, "GE_SHOTSCOUT": "1"})
        dt, _ = run_game(level, e, "scout%d" % rnd, out, args.timeout, sd)
        stats["scout%d_s" % rnd] = round(dt, 1)
        rows = {r["name"]: r for r in load_jsonl(info)}
        n_floor = n_img = 0
        for v in cands:
            r = rows.get(v["name"])
            png = os.path.join(sd, v["name"] + ".png")
            if not r or not r["ok"] or not os.path.exists(png):
                continue
            n_floor += 1
            blank, share = image_stats(png)
            if blank:
                continue
            if v["type"] == "chr" and r["onscreen"] == 0:
                continue                        # the guard did not draw from here
            n_img += 1
            v2 = dict(v)
            v2["eye"] = r["eye"]
            v2["snap"] = 0.0                    # the final eye is in the info line
            v2["tileroom"] = r["tileroom"]
            v2["onscreen"] = r["onscreen"]
            v2["share"] = share
            v2["round"] = rnd
            # lower is better: floor in the target's rooms, target drawn, busier picture, nearer the asked distance
            v2["score"] = (0 if r["tileroom"] in v["rooms"] else 1) + (0 if r["onscreen"] == 1 else 0.6) + share
            allgood.append(v2)
        stats["scout%d" % rnd] = "%d cands, %d with floor, %d good" % (len(cands), n_floor, n_img)
        rounds += 1
        chosen = pick_spread(allgood, targets, [float(d) for d in args.dist.split(",")], want)
        if len(chosen) >= want * len(args.dist.split(",")) * len(targets):
            break
    stats["scout_rounds"] = rounds
    return chosen


def pick_spread(good, targets, dkeys, want):
    """Per target and distance: up to `want` best-scoring views at least 360/(2*want) deg apart."""
    sep = 360.0 / (2.0 * want)
    out = []
    for t in targets:
        for d in dkeys:
            pool = sorted([v for v in good if v["target"] == t["label"] and v["dkey"] == d], key=lambda v: v["score"])
            got = []
            for v in pool:
                if len(got) < want and all(angdiff(v["ang"], g["ang"]) >= sep for g in got):
                    got.append(v)
            for v in pool:                       # still short: relax the spread (but not the same angle again)
                if len(got) < want and v not in got and all(angdiff(v["ang"], g["ang"]) >= 8.0 for g in got):
                    got.append(v)
            got.sort(key=lambda v: v["ang"])
            out.extend(got)
    return out


def make_orbit_views(args, targets):
    views = []
    dists = [float(d) for d in args.dist.split(",")]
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
                              "room": t["rooms"][0] if t["rooms"] else -1, "target": t["label"], "prop": t["prop"], "snap": 0.0})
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
                n = sum(1 for b in st.tobytes() if b > 8)
                vw.setdefault("diff", {})[v] = round(100.0 * n / (im.width * im.height), 2)
                note = "  diff %.2f%% px" % vw["diff"][v]
            dr.text((x + 4, y + 3), "%s  %s%s" % (vw["name"], v, note), fill=(200, 200, 200))
    sheet.save(path)
    return sheet.size


def parse_variants(specs):
    variants = []
    for spec in (specs or ["plain:"]):
        vn, _, envs = spec.partition(":")
        env = {}
        for tok in envs.split():
            k, _, val = tok.partition("=")
            env[k] = val
        variants.append((vn.strip() or "plain", env))
    return variants


def start_env(args):
    """When the shots start: after gameplay begins (default) or an absolute frame count."""
    if args.start_abs is not None:
        return {"GE_SHOTSTART": str(args.start_abs)}
    env = {"GE_SHOTGAME": "1", "GE_SHOTSTART": str(args.start)}
    # fallback only: the give-up tick if "gameplay began" never shows (an intro that is kept, or a skip that fails)
    env["GE_SHOTGAMEMAX"] = str(LEVEL_WAIT.get(str(args.level).lstrip("0"), 1500) if args.keep_intro else 2500)
    if not args.keep_intro and not args.fire:   # skip the attract + intro camera by input: shoot from the first read, let go before gameplay
        env["GE_INPUTSCRIPT"] = "1:ZHOLD;%d:ZREL" % args.skip_reads
    return env


# ---------------------------------------------------------------- --edge

def edge_views(args, eye, target, room, prop):
    """Yaw the camera off the target in fine steps, both ways, from one eye."""
    lo, hi = [float(v) for v in args.edge_range.split(":")]
    ex, ey, ez = eye
    tx, ty, tz = target["pos"]
    ty += args.lift * target["radius"]
    yaw0 = math.atan2(tx - ex, tz - ez)
    hd = math.hypot(tx - ex, tz - ez)
    pitch = math.atan2(ty - ey, hd)
    views = []
    off = lo
    while off <= hi + 1e-6:
        for sgn, tag in ((1, "p"), (-1, "m")):
            yaw = yaw0 + sgn * math.radians(off)
            at = [ex + 1000.0 * math.cos(pitch) * math.sin(yaw), ey + 1000.0 * math.sin(pitch), ez + 1000.0 * math.cos(pitch) * math.cos(yaw)]
            views.append({"name": "e_%s%05.1f" % (tag, off), "eye": [round(c, 1) for c in eye], "at": [round(c, 1) for c in at], "room": room,
                          "prop": prop, "snap": 0.0, "off": off, "sgn": sgn})
        off += args.edge_step
    return views


def run_edge(args, out, targets, eye_view, env_base, stats):
    from PIL import Image, ImageChops, ImageDraw, ImageFilter
    t = targets[0]
    if t["type"] != "chr":
        sys.exit("spotcheck: --edge needs a chr target (guard); %s is a %s" % (t["label"], t["type"]))
    views = edge_views(args, eye_view["eye"], t, eye_view["room"], t["prop"])
    listf = os.path.join(out, "edge.txt")
    write_list(listf, views)
    res = {}
    for tag, hide in (("shown", None), ("hidden", t["prop"])):
        d = os.path.join(out, "edge_" + tag)
        if args.reuse and os.path.isdir(d):      # re-analyse the shots of an earlier run
            res[tag] = (d, {r["name"]: r for r in load_jsonl(os.path.join(out, "edge_%s.jsonl" % tag))})
            continue
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        info = os.path.join(out, "edge_%s.jsonl" % tag)
        if os.path.exists(info):
            os.remove(info)
        e = dict(env_base)
        e.update({"GE_SHOTLIST": listf, "GE_SHOTOUT": d, "GE_SHOTINFO": info})
        if hide is not None:
            e["GE_SHOTHIDE"] = str(hide)
        dt, _ = run_game(args.level, e, "edge_" + tag, out, args.timeout, d)
        stats["edge_%s_s" % tag] = round(dt, 1)
        res[tag] = (d, {r["name"]: r for r in load_jsonl(info)})
    def mask_of(name):
        """The target's pixels: shown minus hidden, at 1/4 size, speckle eroded away."""
        a = Image.open(os.path.join(res["shown"][0], name + ".png")).convert("RGB")
        b = Image.open(os.path.join(res["hidden"][0], name + ".png")).convert("RGB")
        q = (a.width // 4, a.height // 4)
        d = ImageChops.difference(a.resize(q, Image.BILINEAR), b.resize(q, Image.BILINEAR)).convert("L")
        return d.point(lambda x: 255 if x > 40 else 0).filter(ImageFilter.MinFilter(3))

    rows = []
    for v in views:
        m = mask_of(v["name"])
        w, h = m.size
        bw = int(w * 0.18)                   # the outer band the target leaves through
        raw = m.tobytes()
        colsum = [0] * w
        for y in range(h):
            row = raw[y * w:(y + 1) * w]
            for x in range(w):
                if row[x]:
                    colsum[x] += 1
        lcols = sum(1 for x in range(bw) if colsum[x] >= 2)
        rcols = sum(1 for x in range(w - bw, w) if colsum[x] >= 2)
        rows.append({"name": v["name"], "off": v["off"], "sgn": v["sgn"], "l_px": sum(colsum[:bw]), "r_px": sum(colsum[w - bw:]),
                     "l_cols": lcols, "r_cols": rcols, "w": w, "bw": bw, "total_px": sum(colsum),
                     "flag": res["shown"][1].get(v["name"], {}).get("onscreen", -1)})
    report = {}
    THR = 6                                  # eroded px at 1/4 size: a few columns of sliver
    for sgn, tag in ((1, "p"), (-1, "m")):
        seq = sorted([r for r in rows if r["sgn"] == sgn], key=lambda r: r["off"])
        side = "right" if sum(r["r_px"] for r in seq) >= sum(r["l_px"] for r in seq) else "left"
        k = "r" if side == "right" else "l"
        vis = [r for r in seq if r[k + "_px"] >= THR]
        if not vis:
            report[tag] = {"verdict": "target never in the %s edge band in the sweep range" % side}
            continue
        last = max(vis, key=lambda r: r["off"])
        nxt = next((r for r in seq if r["off"] > last["off"]), None)
        cols4 = last[k + "_cols"]
        flagoff = [r["off"] for r in seq if r["flag"] == 1]
        smooth = cols4 * 4 <= 0.017 * last["w"] * 4
        report[tag] = {"edge": side, "last_visible_deg": last["off"], "gone_at_deg": nxt["off"] if nxt else None,
                       "last_visible_cols_px": cols4 * 4, "frame_px": last["w"] * 4,
                       "verdict": ("smooth slide-out (last sliver %d px of %d wide at %.1f deg)" if smooth else "POP (vanished while %d px of %d wide at %.1f deg)")
                       % (cols4 * 4, last["w"] * 4, last["off"]),
                       "game_onscreen_flag_last_deg": max(flagoff) if flagoff else None}
        # strips: the steps around the end, shown / mask rows, cropped to the edge band
        ref = [r for r in seq if abs(r["off"] - last["off"]) <= 5.0 * args.edge_step]
        fw = Image.open(os.path.join(res["shown"][0], seq[0]["name"] + ".png")).size
        sw = int(fw[0] * 0.18)
        sh = fw[1] // 3
        strip = Image.new("RGB", (len(ref) * (sw // 2 + 4), 2 * (sh // 2 + 18)), (20, 20, 20))
        dr = ImageDraw.Draw(strip)
        for ci, r in enumerate(ref):
            for ri, kind in enumerate(("shown", "mask")):
                if kind == "shown":
                    im = Image.open(os.path.join(res["shown"][0], r["name"] + ".png")).convert("RGB")
                    box = (fw[0] - sw, 0, fw[0], fw[1]) if side == "right" else (0, 0, sw, fw[1])
                else:
                    im = mask_of(r["name"]).convert("RGB").resize(fw, Image.NEAREST)
                    box = (fw[0] - sw, 0, fw[0], fw[1]) if side == "right" else (0, 0, sw, fw[1])
                c = im.crop(box).resize((sw // 2, sh // 2), Image.LANCZOS)
                strip.paste(c, (ci * (sw // 2 + 4), ri * (sh // 2 + 18) + 16))
                dr.text((ci * (sw // 2 + 4) + 2, ri * (sh // 2 + 18) + 2), "%s %.1f %s" % (tag, r["off"], kind), fill=(255, 220, 90))
        strip.save(os.path.join(out, "edge_%s_%s.png" % (tag, side)))
        report[tag]["strip"] = os.path.join(out, "edge_%s_%s.png" % (tag, side))
    with open(os.path.join(out, "edge.json"), "w") as f:
        json.dump({"eye": eye_view["eye"], "report": report, "steps": rows}, f, indent=1)
    return report


# ---------------------------------------------------------------- --hud

def run_hud(args, out, variants, stats):
    from PIL import Image, ImageDraw
    shots = {}
    for vn, env in variants:
        vd = os.path.join(out, vn)
        shutil.rmtree(vd, ignore_errors=True)
        os.makedirs(vd)
        e = dict(env)
        e.update(start_env(args))
        e.update({"GE_SHOTHUD": str(args.settle), "GE_SHOTOUT": vd})
        if args.fire:
            e["GE_INPUTSCRIPT"] = "1:ZHOLD"
        dt, _ = run_game(args.level, e, vn, out, args.timeout, vd)
        stats["run_s_" + vn] = round(dt, 1)
        p = os.path.join(vd, "hud.png")
        if not os.path.exists(p):
            sys.exit("spotcheck: variant %s: hud.png was not written - see run-%s.log" % (vn, vn))
        shots[vn] = Image.open(p).convert("RGB")
    names = [v[0] for v in variants]
    f0 = shots[names[0]]
    W, H = f0.size
    cw = args.size
    ch = int(cw * H / W)
    br = (int(W * 0.62), int(H * 0.74), W, H)       # ammo counters sit bottom-right / bottom-left
    bl = (0, int(H * 0.74), int(W * 0.38), H)
    cw2 = int(cw * 0.8)
    sheet = Image.new("RGB", (cw + 2 * cw2 + 8, 18 + len(names) * (max(ch, int(cw2 * (br[3] - br[1]) / (br[2] - br[0]))) + 4)), (24, 24, 24))
    dr = ImageDraw.Draw(sheet)
    y = 18
    for vn in names:
        im = shots[vn]
        dr.text((4, y - 14), "variant: %s   full | bottom-left crop | bottom-right crop" % vn, fill=(255, 220, 90))
        sheet.paste(im.resize((cw, ch), Image.LANCZOS), (0, y))
        c1 = im.crop(bl)
        c2 = im.crop(br)
        sheet.paste(c1.resize((cw2, int(cw2 * c1.height / c1.width)), Image.LANCZOS), (cw + 4, y))
        sheet.paste(c2.resize((cw2, int(cw2 * c2.height / c2.width)), Image.LANCZOS), (cw + cw2 + 8, y))
        y += max(ch, int(cw2 * c2.height / c2.width)) + 18
        c2.save(os.path.join(out, vn, "hud_br.png"))
        c1.save(os.path.join(out, vn, "hud_bl.png"))
    sheet = sheet.crop((0, 0, sheet.width, y))
    sp = os.path.join(out, "hud_sheet.png")
    sheet.save(sp)
    return sp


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
    ap.add_argument("--orbit", action="store_true")
    ap.add_argument("--variant", action="append", default=[])
    ap.add_argument("--name")
    ap.add_argument("--settle", type=int, default=8)
    ap.add_argument("--start", type=int, default=60, help="frames to wait after gameplay begins")
    ap.add_argument("--start-abs", type=int, default=None, help="old behaviour: frames after the level is up")
    ap.add_argument("--keep-dump")
    ap.add_argument("--size", type=int, default=320)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--ini", action="append", default=[])
    ap.add_argument("--edge", action="store_true")
    ap.add_argument("--edge-range", default="30:100")
    ap.add_argument("--edge-step", type=float, default=1.0)
    ap.add_argument("--reuse", action="store_true", help="--edge: re-analyse the shots already in the output dir")
    ap.add_argument("--keep-intro", action="store_true", help="do not skip the attract / intro camera (default: a short fire hold from the first read skips them)")
    ap.add_argument("--skip-reads", type=int, default=120, help="controller reads the intro-skip fire is held (about 2 per frame)")
    ap.add_argument("--hud", action="store_true")
    ap.add_argument("--fire", action="store_true")
    args = ap.parse_args()
    if not args.hud and not args.target and not args.at:
        ap.error("need --target or --at (or --hud)")
    if not os.path.exists(EXE):
        sys.exit("spotcheck: %s not built" % EXE)

    name = args.name or "L%s_%s" % (args.level, re.sub(r"\W+", "_", "hud" if args.hud else (args.target or args.at)))
    if args.edge:
        name += "_edge"
    out = os.path.join(ROOT, "scratch", "spot", name)
    os.makedirs(out, exist_ok=True)
    stats = {}
    variants = parse_variants(args.variant)
    names = [v[0] for v in variants]

    with IniOverride(args.ini):
        if args.hud:
            sp = run_hud(args, out, variants, stats)
            print("hud sheet: %s\nstats: %s" % (sp, stats))
            return

        dump = args.keep_dump or os.path.join(out, "props.jsonl")
        if not args.keep_dump:
            e = {"GE_PROPDUMP": dump, "GE_QUITFRAME": "6000"}
            e.update(start_env(args))
            dt, _ = run_game(args.level, e, "dump", out, args.timeout)
            stats["dump_s"] = round(dt, 1)
        rows = load_jsonl(dump)
        targets = parse_targets(args, rows)
        listf = os.path.join(out, "views.txt")
        env_base = start_env(args)

        if args.orbit:
            views = make_orbit_views(args, targets)
        else:
            views = scout(args, args.level, out, targets, listf, env_base, stats)
            if not views:
                sys.exit("spotcheck: auto-pick found no usable eye for /%s/ in 3 rounds (see scout*.jsonl, scout*/); try --orbit, --dist or --at" % (args.target or args.at))
            want = args.angles * len(args.dist.split(",")) * len(targets)
            if len(views) < want:
                print("spotcheck: only %d of %d wanted views found" % (len(views), want))

        if args.edge:
            best = views[0] if args.orbit else min(views, key=lambda v: v["score"])
            rep = run_edge(args, out, targets, best, env_base, stats)
            print("edge eye: %s (room %s)" % (best["eye"], best["room"]))
            for tag, r in rep.items():
                print("%s: %s" % (tag, json.dumps(r)))
            print("stats: %s" % stats)
            return

        write_list(listf, views)
        stats["views"] = len(views)
        for vn, env in variants:
            vd = os.path.join(out, vn)
            shutil.rmtree(vd, ignore_errors=True)
            os.makedirs(vd)
            e = dict(env_base)
            e.update(env)
            e.update({"GE_SHOTLIST": listf, "GE_SHOTOUT": vd, "GE_SHOTSETTLE": str(args.settle)})
            dt, log = run_game(args.level, e, vn, out, args.timeout, vd)
            stats["run_s_" + vn] = round(dt, 1)
            miss = [v["name"] for v in views if not os.path.exists(os.path.join(vd, v["name"] + ".png"))]
            if miss:
                sys.exit("spotcheck: variant %s: %d of %d shots missing (%s...) - see run-%s.log" % (vn, len(miss), len(views), miss[0], vn))

    sheet = os.path.join(out, "sheet.png")
    stats["sheet_px"] = contact_sheet(views, names, out, args.size, sheet)
    stats["sheet_kb"] = os.path.getsize(sheet) // 1024
    keys = ("tileroom", "onscreen", "share", "round", "score")
    meta = {"level": args.level, "target": args.target or args.at, "variants": {n: e for n, e in variants}, "stats": stats,
            "views": [dict({k: v[k] for k in ("name", "eye", "at", "room", "target", "diff") if k in v},
                           **{k: v[k] for k in keys if k in v},
                           camview="GE_CAMVIEW=\"%s,0,%d\"" % (",".join("%g" % c for c in v["eye"] + v["at"]), v["room"])) for v in views]}
    with open(os.path.join(out, "views.json"), "w") as f:
        json.dump(meta, f, indent=1)
    print("sheet: %s\nviews: %s\nstats: %s" % (sheet, os.path.join(out, "views.json"), stats))


if __name__ == "__main__":
    main()
