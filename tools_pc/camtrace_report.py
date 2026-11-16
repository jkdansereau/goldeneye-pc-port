#!/usr/bin/env python3
"""D1216: summarise a GE_CAMTRACE file. Usage: camtrace_report.py <trace> [t0_s t1_s]

t0/t1 are seconds after the first trace line and bound the steady-turn window.
Constant input should give constant steps at every level printed here.
"""
import collections
import statistics as st
import sys


def wrap(d):
    while d > 180:
        d -= 360
    while d < -180:
        d += 360
    return d


def desc(name, xs, unit=""):
    if len(xs) < 2:
        print(f"{name}: n={len(xs)}")
        return
    s = sorted(xs)
    m = st.mean(xs)
    sd = st.pstdev(xs)
    cv = (sd / abs(m) * 100) if m else 0
    print(f"{name}: n={len(xs)} mean={m:.4f}{unit} sd={sd:.4f} cv={cv:.1f}% min={s[0]:.4f} "
          f"p1={s[len(s)//100]:.4f} p50={s[len(s)//2]:.4f} p99={s[-1-len(s)//100]:.4f} max={s[-1]:.4f}")


def main():
    ev = collections.defaultdict(list)
    t00 = None
    for line in open(sys.argv[1], errors="replace"):
        p = line.split()
        if len(p) < 3:
            continue
        try:
            t = int(p[1])
            if t00 is None:
                t00 = t
            ev[p[0]].append([(t - t00) / 1e6] + [float(x) for x in p[2:]])
        except ValueError:
            continue
    t0 = float(sys.argv[2]) if len(sys.argv) > 2 else 0.0
    t1 = float(sys.argv[3]) if len(sys.argv) > 3 else 1e9
    for k in ev:
        ev[k] = [r for r in ev[k] if t0 <= r[0] <= t1]
    print({k: len(v) for k, v in sorted(ev.items())})

    D = ev["D"]
    desc("present gap ms", [(b[0] - a[0]) * 1e3 for a, b in zip(D, D[1:])])
    desc("present late us", [r[2] for r in D])
    desc("present swap us", [r[3] for r in D])
    steps = [wrap(b[5] - a[5]) for a, b in zip(D, D[1:])]
    desc("DRAWN yaw step deg/present", steps)
    rate = [wrap(b[5] - a[5]) / max(b[0] - a[0], 1e-4) for a, b in zip(D, D[1:])]
    desc("DRAWN yaw rate deg/s (by swap time)", rate)
    sim = [b[4] - a[4] for a, b in zip(D, D[1:])]
    desc("sim step us/present", sim)
    print("why", collections.Counter(int(r[7]) for r in D))
    odd = [s for i, s in enumerate(steps) if D[i + 1][1] % 2 == 1]
    even = [s for i, s in enumerate(steps) if D[i + 1][1] % 2 == 0]
    desc("  yaw step into odd slots", odd)
    desc("  yaw step into even slots", even)

    C = ev["C"]
    desc("game theta step deg/frame", [wrap(b[1] - a[1]) for a, b in zip(C, C[1:])])
    desc("game frame gap ms (C)", [(b[0] - a[0]) * 1e3 for a, b in zip(C, C[1:])])
    print("g_ClockTimer", collections.Counter(int(r[6]) for r in C))
    print("autoaim nonzero frames", sum(1 for r in C if r[3] or r[4]), "of", len(C))
    F = ev["F"]
    print("deltaFrames", collections.Counter(int(r[1]) for r in F))
    R = ev["R"]
    print("retraces", len(R), "gated-by-interval", sum(1 for r in R if r[1] < r[2]),
          "pendingGfx", collections.Counter(int(r[3]) for r in R))
    desc("retrace gap ms", [(b[0] - a[0]) * 1e3 for a, b in zip(R, R[1:])])
    I = ev["I"]
    print("interp n", collections.Counter(int(r[4]) for r in I))
    desc("interp dS us", [r[2] for r in I])
    desc("interp delay A-S us", [r[3] for r in I])
    if I and len(I[0]) > 5:
        desc("alpha[0]", [r[5] for r in I if len(r) > 5])
    if len(I) and len(I[0]) > 6:
        desc("alpha[1]", [r[6] for r in I if len(r) > 6])
    P = ev["P"]
    desc("poll gap ms", [(b[0] - a[0]) * 1e3 for a, b in zip(P, P[1:])])
    desc("poll raw dx", [r[1] for r in P])
    H = ev["H"]
    desc("hip applied deg/poll", [r[1] for r in H])

    # Worst stretches of drawn motion.
    if steps:
        m = st.median(steps)
        bad = [(D[i + 1][0], s) for i, s in enumerate(steps) if m and abs(s - m) > 0.5 * abs(m)]
        print(f"steps off median by >50%: {len(bad)} of {len(steps)}; first:",
              [(round(t, 3), round(s, 3)) for t, s in bad[:12]])


if __name__ == "__main__":
    main()
