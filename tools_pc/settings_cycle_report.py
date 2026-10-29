#!/usr/bin/env python3
"""settings_cycle_report.py -- check a GE_SETTINGSCYCLE run log (D963).

Usage: settings_cycle_report.py <ge007.log> [--draw-budget-ms N] [--rebuild-budget-ms N]
                                     [--allow-nochange KEY,...]

Reads the SETCYCLE lines written by optionsSettingsCycleTick
(port/src/optionsoverlay.c) and attributes every D583 SLOW frame, SHADERWARM
rebuild and "live config applied" line to the row being cycled when it was
logged (log order; a row's window runs from its "begin" line to the next
row's). Fails (exit 1) on:
  - no "SETCYCLE done" line (crash, hang, or the walk never started)
  - a row that never changed value (unless --allow-nochange names it)
  - a row whose original value did not come back
  - a shader rebuild while cycling any row but the texture filter
  - a slow frame drawn over the budget (default 50 ms; REBUILD_OK rows get
    --rebuild-budget-ms, default 500 ms) while cycling a row
  - a live video key whose change never reached the render thread
  - no orderly quit line
  - D1192 chaos runs (GE_SETTINGSCYCLE_CHAOS): a slow frame over budget after a
    random change (blamed on the last row changed), or a restore failure
"""
import re
import sys

# Rows whose change legitimately rebuilds the texture cache + shaders (D963).
REBUILD_OK = {"Video.TextureFilter"}
# A filter change recompiles the whole shader set: the first frame after it is a
# one-time hitch, not a pacing regression. Measured 2026-10-17 (candidate
# v0.6.0-d957): 296.3 ms worst draw on the TextureFilter walk, all of it in the
# frames carrying `SHADERWARM: compiled N`. Give rebuild rows their own budget so
# a real stall (seconds) still fails while the expected rebuild hitch does not.
REBUILD_BUDGET_MS = 500.0
# video.c VCFG_* bits: the live keys that must reach the render thread.
LIVE_MASK = {"Video.VSync": 1, "Video.FpsCap": 2, "Video.TextureFilter": 4,
             "Video.FovScale": 8, "Video.Anisotropy": 16, "Video.SafeAreaCrop": 32}

RE_BEGIN = re.compile(r"SETCYCLE begin (\S+) = (\S+) frame (-?\d+)")
RE_ROW = re.compile(r"SETCYCLE row (\S+): changed (\d+) of (\d+) steps, restore (\w+) \(orig (\S+) now (\S+)\)")
RE_SKIP = re.compile(r"SETCYCLE skip (\S+) \((.*)\)")
RE_DONE = re.compile(r"SETCYCLE done: (\d+) rows, (\d+) unchanged, (\d+) restore failures")
RE_SLOW = re.compile(r"D583 SLOW frame (\d+):.*?draw (\d+) us.*?shaders (\d+) \((\d+) us\)")
RE_WARM = re.compile(r"SHADERWARM: compiled (\d+)")
RE_LIVE = re.compile(r"live config applied mask=([0-9a-fA-F]+)")
RE_CHAOS = re.compile(r"SETCYCLE chaos (\S+) (\S+) -> (\S+) frame")
RE_CHAOS_FAIL = re.compile(r"SETCYCLE chaos restore FAIL (\S+)")


def main(argv):
    global REBUILD_BUDGET_MS
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    budget_ms = 50.0
    allow = set()
    i = 2
    while i < len(argv):
        if argv[i] == "--draw-budget-ms":
            budget_ms = float(argv[i + 1]); i += 2
        elif argv[i] == "--rebuild-budget-ms":
            REBUILD_BUDGET_MS = float(argv[i + 1]); i += 2
        elif argv[i] == "--allow-nochange":
            allow |= set(k for k in argv[i + 1].split(",") if k); i += 2
        else:
            print("unknown option " + argv[i]); return 2

    rows = {}       # key -> dict
    order = []
    cur = None      # row whose window we are in
    pre = {"slow": 0, "warm": 0}
    done = None
    quit_ok = False
    skipped = []
    chaos = {"steps": 0, "keys": {}, "over": [], "restore_fail": []}
    chaos_cur = None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = RE_BEGIN.search(line)
            if m:
                cur = m.group(1)
                rows[cur] = {"slow": 0, "maxdraw": 0.0, "shaders": 0, "warm": 0,
                             "live": 0, "result": None}
                order.append(cur)
                continue
            m = RE_ROW.search(line)
            if m and m.group(1) in rows:
                rows[m.group(1)]["result"] = (int(m.group(2)), int(m.group(3)), m.group(4),
                                              m.group(5), m.group(6))
                continue
            m = RE_CHAOS.search(line)
            if m:
                chaos_cur = m.group(1)
                chaos["steps"] += 1
                chaos["keys"][chaos_cur] = chaos["keys"].get(chaos_cur, 0) + 1
                continue
            m = RE_CHAOS_FAIL.search(line)
            if m:
                chaos["restore_fail"].append(m.group(1))
                continue
            m = RE_SKIP.search(line)
            if m:
                skipped.append("%s (%s)" % m.groups())
                continue
            m = RE_DONE.search(line)
            if m:
                done = tuple(int(x) for x in m.groups())
                cur = None
                continue
            if "video: exiting" in line:
                quit_ok = True
            tgt = rows[cur] if cur else None
            m = RE_SLOW.search(line)
            if m and chaos_cur is not None and done is None:
                draw_ms = int(m.group(2)) / 1000.0
                lim = REBUILD_BUDGET_MS if chaos_cur in REBUILD_OK else budget_ms
                if draw_ms > lim:
                    chaos["over"].append("%s: frame %s drew %.1f ms (budget %.0f)"
                                         % (chaos_cur, m.group(1), draw_ms, lim))
                continue
            if m:
                if tgt is None:
                    pre["slow"] += 1
                else:
                    tgt["slow"] += 1
                    tgt["maxdraw"] = max(tgt["maxdraw"], int(m.group(2)) / 1000.0)
                    tgt["shaders"] += int(m.group(3))
                continue
            m = RE_WARM.search(line)
            if m:
                if tgt is None:
                    pre["warm"] += 1
                else:
                    tgt["warm"] += 1
                continue
            m = RE_LIVE.search(line)
            if m and tgt is not None:
                tgt["live"] |= int(m.group(1), 16)

    fails = []
    if done is None:
        fails.append("no 'SETCYCLE done' line (crash, hang, or the walk never started)")
    if not quit_ok:
        fails.append("no orderly quit line ('video: exiting')")
    print("%-34s %8s %6s %5s %8s %6s %s" % ("row", "changed", "restore", "slow", "maxdraw", "rebuild", "notes"))
    for k in order:
        r = rows[k]
        notes = []
        res = r["result"]
        if res is None:
            notes.append("NO RESULT")
            fails.append(k + ": no result line")
            res = (0, 0, "?", "?", "?")
        changed, steps, restore = res[0], res[1], res[2]
        if changed == 0:
            if k in allow:
                notes.append("unchanged (allowed)")
            else:
                notes.append("UNCHANGED")
                fails.append(k + ": value never changed")
        if restore != "ok":
            notes.append("RESTORE FAILED (orig %s now %s)" % (res[3], res[4]))
            fails.append(k + ": original value not restored")
        rebuilt = r["warm"] > 0 or r["shaders"] > 0
        if rebuilt and k not in REBUILD_OK:
            notes.append("SHADER REBUILD")
            fails.append(k + ": shader rebuild while cycling (%d warm, %d compiled in slow frames)" % (r["warm"], r["shaders"]))
        draw_budget = REBUILD_BUDGET_MS if k in REBUILD_OK else budget_ms
        if r["maxdraw"] > draw_budget:
            notes.append("DRAW OVER BUDGET")
            fails.append(k + ": slow frame drew %.1f ms (budget %.0f)" % (r["maxdraw"], draw_budget))
        if k in LIVE_MASK and changed and not (r["live"] & LIVE_MASK[k]):
            notes.append("NOT APPLIED")
            fails.append(k + ": live change never reached the render thread")
        print("%-34s %4d/%-3d %6s %5d %7.1fms %6s %s" % (
            k, changed, steps, restore, r["slow"], r["maxdraw"],
            "yes" if rebuilt else "-", ", ".join(notes)))
    if done:
        print("\nrows %d, unchanged %d, restore failures %d; before the walk: %d slow frames, %d shader warms"
              % (done[0], done[1], done[2], pre["slow"], pre["warm"]))
    if skipped:
        print("skipped: " + "; ".join(skipped))
    if done and done[2] > 0:
        fails.append("%d row(s) not restored" % done[2])
    if chaos["steps"]:
        print("\nchaos: %d random changes over %d rows" % (chaos["steps"], len(chaos["keys"])))
        for o in chaos["over"]:
            fails.append("chaos " + o)
        for k in chaos["restore_fail"]:
            fails.append("chaos: " + k + " not restored")
    if fails:
        print("\nFAIL (%d):" % len(fails))
        for f in fails:
            print("  - " + f)
        return 1
    print("\nPASS")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
