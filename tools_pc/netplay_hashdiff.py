#!/usr/bin/env python3
"""D1073: join two GE_NETHASH logs (host, client) on the STATE seq and report
per-section agreement plus the first divergent seq.

Usage: netplay_hashdiff.py <host.log> <client.log> [--gate sec1,sec2,...]

Exit 0 when every section named on --gate agrees at every joined seq (no gate
given: report only, exit 0). Exit 1 on a gated divergence, 2 on a bad input or
when nothing joined (a gate that compared nothing is not a pass).

Sections: players, doors, chrs.discrete, objs, objectives (hashes) and
chrs.pos (quantized positions; reported as a max error, never gated).
"""
import argparse
import math
import re
import sys

LINE = re.compile(r"NETHASH seq=(\d+) stage=(-?\d+) (.*)")
HASHED = ["players", "doors", "chrs.discrete", "objs", "objectives"]


def parse(path):
    """seq -> list of {section: value} (a seq can be sampled more than once,
    e.g. a client re-stamping the same applied seq)."""
    out = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for ln in f:
            m = LINE.search(ln)
            if not m:
                continue
            seq = int(m.group(1))
            fields = dict(tok.split("=", 1) for tok in m.group(3).split() if "=" in tok)
            fields["stage"] = m.group(2)
            out.setdefault(seq, []).append(fields)
    return out


def lag_ok(host, seqs, s, c, lag):
    """chrs.discrete lag window: per guard, client tuple in {host tuple at s .. s-lag samples}."""
    cl = c.get("chrs.list")
    if cl is None:
        return False
    i = seqs.index(s)
    cands = []
    for j in range(max(0, i - lag), i + 1):
        hl = host[seqs[j]][-1].get("chrs.list")
        if hl is not None:
            cands.append(hl.split("/"))
    ct = cl.split("/")
    for gi, tup in enumerate(ct):
        if not any(gi < len(h) and h[gi] == tup for h in cands):
            return False
    return bool(cands)


def pos_list(s):
    pts = []
    for item in s.split("/"):
        if item == "-":
            pts.append(None)
        else:
            try:
                pts.append(tuple(int(v) for v in item.split(",")))
            except ValueError:
                pts.append(None)
    return pts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("client")
    ap.add_argument("--gate", default="", help="comma list of sections that must agree")
    ap.add_argument("--lag", type=int, default=1,
                    help="R2 (D1078) lag window for chrs.discrete: the client renders ~4 host frames behind, "
                         "so a sample whose hash differs still AGREEs when every guard's chrs.list tuple "
                         "(chrnum:live:act:anim:hidden) equals the host's tuple at the same seq or at one "
                         "of the previous LAG host samples (default 1; 0 = exact hashes only)")
    a = ap.parse_args()
    gate = [g for g in a.gate.split(",") if g]
    for g in gate:
        if g not in HASHED:
            print("netplay_hashdiff: cannot gate '%s' (gateable: %s)" % (g, ",".join(HASHED)))
            return 2

    try:
        host, client = parse(a.host), parse(a.client)
    except OSError as e:
        print("netplay_hashdiff: %s" % e)
        return 2
    seqs = sorted(set(host) & set(client))
    print("host samples: %d seqs, client samples: %d seqs, joined: %d"
          % (len(host), len(client), len(seqs)))
    if not seqs:
        print("netplay_hashdiff: no common seq (nothing compared)")
        return 2

    # D1079: a seq whose host and client stamps name different stages compares two
    # different levels (an orphaned client): drop it from every section and report
    # it; with a --gate it is a failure of its own.
    mis = [s for s in seqs if any(c.get("stage") != host[s][-1].get("stage") for c in client[s])]
    fail = False
    if mis:
        print("  stage-mismatch %d joined sample(s) compare different stages (first seq=%s, host stage %s vs client %s)"
              " -- excluded from the sections below%s"
              % (len(mis), mis[0], host[mis[0]][-1].get("stage"), client[mis[0]][0].get("stage"),
                 " [gated]" if gate else ""))
        if gate:
            fail = True
        ms = set(mis)
        seqs = [s for s in seqs if s not in ms]
        if not seqs:
            print("netplay_hashdiff: no same-stage seq (nothing compared)")
            return 2
    for sec in HASHED:
        total = bad = windowed = 0
        first = None
        for s in seqs:
            # the host's value at this seq vs every client sample stamped with it
            hv = host[s][-1].get(sec)
            for c in client[s]:
                cv = c.get(sec)
                if hv is None or cv is None:
                    continue
                total += 1
                if hv != cv and sec == "chrs.discrete" and a.lag > 0 and lag_ok(host, seqs, s, c, a.lag):
                    windowed += 1
                    continue
                if hv != cv:
                    bad += 1
                    if first is None:
                        first = s
        # D1076: the doors section also reports PERSISTENT mismatches. Host and client
        # stamp the same STATE seq bucket a frame or two apart and a door event rides
        # the reliable channel, so a sample taken inside a door transition can differ
        # for those frames (a transient); a desync persists across the next sample.
        # Doors are gated on persistent mismatches only (raw count is still printed).
        pers = 0
        if sec == "doors" and bad:
            diffs = []
            for s in seqs:
                hv = host[s][-1].get(sec)
                for c in client[s]:
                    cv = c.get(sec)
                    if hv is not None and cv is not None:
                        diffs.append(hv != cv)
            pers = sum(1 for i, d in enumerate(diffs) if d and ((i > 0 and diffs[i - 1]) or (i + 1 < len(diffs) and diffs[i + 1])))
        eff = pers if sec == "doors" else bad
        verdict = "AGREE" if eff == 0 and total else ("NO DATA" if not total else "DIVERGE")
        extra = "" if bad == 0 else " (%d/%d samples differ, first seq=%s)" % (bad, total, first)
        if sec == "doors" and bad:
            extra += " [persistent (2+ consecutive): %d]" % pers
        if windowed:
            extra += " [%d sample(s) matched only inside the lag window of %d host sample(s)]" % (windowed, a.lag)
        gated = " [gated]" if sec in gate else ""
        print("  %-14s %s%s%s" % (sec, verdict, extra, gated))
        if sec in gate and (eff or not total):
            fail = True

    # D1076: how many joined samples had any door not fully closed (host side):
    # 0 means the doors section compared nothing but closed doors (vacuous).
    nopen = sum(1 for s in seqs if int(host[s][-1].get("doors.open", "0") or 0) > 0)
    print("  doors.open     %d of %d joined samples had a door not fully closed (host)" % (nopen, len(seqs)))

    # chrs.pos: max error across the joined samples (never gated)
    worst = 0.0
    errs = []
    compared = 0
    for s in seqs:
        hp = host[s][-1].get("chrs.pos")
        if hp is None:
            continue
        hpts = pos_list(hp)
        for c in client[s]:
            cp = c.get("chrs.pos")
            if cp is None:
                continue
            for h, q in zip(hpts, pos_list(cp)):
                if h is None or q is None:
                    continue
                compared += 1
                e = math.dist(h, q)
                errs.append(e)
                worst = max(worst, e)
    if compared:
        errs.sort()
        p50 = errs[len(errs) // 2]
        p99 = errs[min(len(errs) - 1, int(len(errs) * 0.99))]
        print("  %-14s max error %.1f units over %d chr samples [not gated]"
              % ("chrs.pos", worst, compared))
        print("  chrs.pos.p50=%.1f chrs.pos.p99=%.1f" % (p50, p99))
    else:
        print("  %-14s NO DATA [not gated]" % "chrs.pos")

    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
