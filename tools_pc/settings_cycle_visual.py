#!/usr/bin/env python3
"""settings_cycle_visual.py -- does each F10 row visibly change the picture? (D1192)

Usage: settings_cycle_visual.py <ge007.log> <work dir> [--pix-thresh N]

Reads the "SETCYCLE shot <key> <path> value <v>" lines a
GE_SETTINGSCYCLE_SHOTS run writes (tools_pc/settings_cycle.sh --shots). Per
row: base0 and base1 are two shots at the original value, one step apart, so
their difference is what the live scene does by itself (guards, animation,
flicker) -- the motion floor. Every step's shot is compared with base0. A row
VISIBLY changes the picture when its largest step difference clears the floor
by a margin; otherwise it reads "no visible change". Rows that are not meant
to change the picture (audio, input, gameplay) are reported, not judged.

Writes <work>/visual/<key>.png per row: base0 | the step that changed most |
the changed pixels in red, for a by-eye look at any row it flags.
Exit 0 when every row had its shots; 1 when shots are missing (the capture
failed) -- a "no visible change" verdict is a finding to look at, not a fail.
"""
import os
import re
import sys

import numpy as np
from PIL import Image

RE_SHOT = re.compile(r"SETCYCLE shot (\S+) (\S+) value (\S+) frame")
# Row-key prefixes expected to change the rendered image.
VISUAL_PREFIXES = ("Video.", "Hud.", "Crosshair", "Game.Crosshair")


def load(path):
    try:
        return np.asarray(Image.open(path).convert("RGB"), dtype=np.int16)
    except (OSError, ValueError):
        return None


def changed(a, b, thresh):
    """Fraction of pixels whose largest channel moved more than thresh."""
    if a is None or b is None or a.shape != b.shape:
        return None, None
    m = np.abs(a - b).max(axis=2) > thresh
    return float(m.mean()), m


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    log, work = argv[1], argv[2]
    thresh = 24
    if "--pix-thresh" in argv:
        thresh = int(argv[argv.index("--pix-thresh") + 1])
    rows, order = {}, []
    with open(log, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = RE_SHOT.search(line)
            if not m:
                continue
            key, path, val = m.groups()
            if key not in rows:
                rows[key] = []
                order.append(key)
            rows[key].append((os.path.basename(path).rsplit("_", 1)[-1][:-4], os.path.join(work, path), val))
    if not order:
        print("no SETCYCLE shot lines in " + log)
        return 1
    outdir = os.path.join(work, "visual")
    os.makedirs(outdir, exist_ok=True)
    missing = []
    print("%-34s %8s %8s %-18s %s" % ("row", "motion%", "change%", "verdict", "most-changed step (value)"))
    flagged = []
    for key in order:
        shots = {lab: (p, v) for lab, p, v in rows[key]}
        if "base0" not in shots or "base1" not in shots:
            missing.append(key + ": base shots missing")
            continue
        b0 = load(shots["base0"][0])
        b1 = load(shots["base1"][0])
        floor, _ = changed(b0, b1, thresh)
        if floor is None:
            missing.append(key + ": base shot unreadable")
            continue
        best, best_lab, best_img, best_mask = 0.0, None, None, None
        for lab, (p, v) in shots.items():
            if not lab.startswith("s"):
                continue
            img = load(p)
            frac, mask = changed(b0, img, thresh)
            if frac is None:
                missing.append("%s: %s unreadable" % (key, lab))
                continue
            if frac >= best:
                best, best_lab, best_img, best_mask = frac, lab, img, mask
        if best_lab is None:
            missing.append(key + ": no step shots")
            continue
        visual = key.startswith(VISUAL_PREFIXES)
        # A frozen world (D1192 freeze) has a 0 floor: any change is the
        # setting's (a crosshair recolour is ~0.1%); a moving scene needs margin.
        visible = best > (0.0002 if floor == 0.0 else max(2.0 * floor + 0.002, 0.005))
        if visible:
            verdict = "visible"
        elif visual:
            verdict = "NO VISIBLE CHANGE"
            flagged.append(key)
        else:
            verdict = "no change (n/a)"
        print("%-34s %7.2f%% %7.2f%% %-18s %s (%s)" % (key, 100 * floor, 100 * best, verdict,
                                                       best_lab, shots[best_lab][1]))
        heat = b0.copy()
        heat[best_mask] = (255, 0, 0)
        strip = np.concatenate([b0, best_img, heat], axis=1).clip(0, 255).astype(np.uint8)
        Image.fromarray(strip).save(os.path.join(outdir, key + ".png"))
    if flagged:
        print("\nlook at (display rows with no visible change in this scene): " + ", ".join(flagged))
    print("side-by-sides: " + outdir)
    if missing:
        print("\nMISSING SHOTS (%d):" % len(missing))
        for m in missing:
            print("  - " + m)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
