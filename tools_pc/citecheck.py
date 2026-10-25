#!/usr/bin/env python3
"""citecheck.py — measure the `file:line` citation debt in the reference docs (D1161).

Why this exists: docs/dev/findings.md and docs/porting-notes.md carry thousands of
`file:line` citations. They were written against the file state AT ENTRY TIME, so a
citation can stop resolving for three perfectly different reasons, and only one of them
is a bug:

  A  EXTERNAL          the cited file is not ours (the Perfect Dark port's pd_port/...,
                      Dab's gebean.c / gebeanstage.c, SDL headers, a vendored tool).
                      Legitimate. A fresh clone does not have those files and never should.
  B  DELETED          the file was ours and left the tree (frontoptions.c's old MENU_PC_OPTIONS
                      era screens, a pulled feature's file). Historical record, not a defect.
  C  PAST-EOF         the file is in the tree and SHORTER than the cited line. This is the
                      one worth reading: the citation points at a state the file no longer
                      has (usually because the file was gutted by a later finding).

Exit code is always 0 unless the doc file cannot be read: this is a measurement, not a
gate. A C-count that climbs between two runs is the signal.

Usage:
  python tools_pc/citecheck.py                       # the three reference docs
  python tools_pc/citecheck.py --check docs/dev/findings.md
  python tools_pc/citecheck.py --top 40 --show C     # only bucket C, 40 rows
"""
import argparse
import os
import re
import subprocess
import sys
from collections import defaultdict

DOC_DEFAULTS = ["docs/dev/findings.md", "docs/porting-notes.md", "docs/ROADMAP.md"]
CITE = re.compile(r"\b([A-Za-z0-9_./+-]+\.(?:c|h|cpp|hpp|s|S)):(\d{2,6})\b")

# Names that are known-external even though they look like our files. Anything under a
# path we do not vendor (pd_port/, tools we reference but do not ship) is A by rule.
EXTERNAL_HINTS = ("pd_port/", "gebean", "mupen", "raphnet", "SDL_", "ports/src/net")


def repo_files():
    out = subprocess.run(["git", "ls-files"], capture_output=True, text=True)
    if out.returncode != 0:
        sys.stderr.write("citecheck: `git ls-files` failed: %s\n" % (out.stderr or "").strip())
        return []
    return [f.replace("\\", "/") for f in out.stdout.split() if f]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("docs", nargs="*", help="doc files to scan (default: the three trackers)")
    ap.add_argument("--top", type=int, default=25, help="rows to print per bucket")
    ap.add_argument("--show", default="ABC", choices=["A", "B", "C", "AB", "AC", "BC", "ABC"],
                    help="which buckets to list")
    args = ap.parse_args()

    docs = args.docs or DOC_DEFAULTS
    files = repo_files()
    if not files:
        sys.stderr.write("citecheck: no tracked files found (run inside the repo)\n")
        return 1
    by_base = defaultdict(list)
    for p in files:
        by_base[os.path.basename(p)].append(p)

    wc = {}
    def lines_of(p):
        if p not in wc:
            try:
                with open(p, encoding="utf-8", errors="ignore") as f:
                    wc[p] = sum(1 for _ in f)
            except OSError:
                wc[p] = None
        return wc[p]

    A, B, C = [], [], []
    scanned = 0
    for doc in docs:
        if not os.path.exists(doc):
            sys.stderr.write("citecheck: missing %s\n" % doc)
            return 1
        with open(doc, encoding="utf-8", errors="ignore") as f:
            for i, line in enumerate(f, 1):
                for m in CITE.finditer(line):
                    name, cited = m.group(1), int(m.group(2))
                    scanned += 1
                    base = os.path.basename(name)
                    if "/" in name:
                        cands = [name] if os.path.exists(name) else []
                    else:
                        cands = [c for c in by_base.get(base, []) if os.path.exists(c)]
                    if not cands:
                        rec = (doc, i, name, cited)
                        if any(h in name for h in EXTERNAL_HINTS) or "/" in name:
                            A.append(rec)
                        else:
                            B.append(rec)
                    elif not any((lines_of(c) or 0) >= cited for c in cands):
                        widest = max(cands, key=lambda c: lines_of(c) or 0)
                        C.append((doc, i, name, cited, widest, lines_of(widest)))

    print("citecheck: %d citation(s) scanned across %s" % (scanned, ", ".join(docs)))
    print("  A external reference (not our file; expected in a fresh clone): %d" % len(A))
    print("  B stale-internal (ours, file no longer in the tree): %d" % len(B))
    print("  C past-EOF in a tracked file (the bucket worth reading): %d" % len(C))
    if "A" in args.show:
        for doc, i, name, cited in A[:args.top]:
            print("   A %s:%d  %s:%d" % (doc, i, name, cited))
    if "B" in args.show:
        for doc, i, name, cited in B[:args.top]:
            print("   B %s:%d  %s:%d  (no such file in this repo)" % (doc, i, name, cited))
    if "C" in args.show:
        uniq = {}
        for doc, i, name, cited, widest, w in C:
            uniq.setdefault((name, cited), []).append((doc, i, widest, w))
        print("  C, distinct citations: %d" % len(uniq))
        for (name, cited), hits in list(uniq.items())[:args.top]:
            doc, i, widest, w = hits[0]
            print("   C %s:%d  %s:%d  -> %s has %s lines  (%d mention(s))"
                  % (doc, i, name, cited, widest, w, len(hits)))
    print("citecheck note: A and B are historical or external by design; do not 'fix' them.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
