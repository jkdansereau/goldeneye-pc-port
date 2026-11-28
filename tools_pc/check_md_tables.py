#!/usr/bin/env python3
"""check_md_tables.py — GFM table lint for the tracked markdown docs.

Why this exists (D1241): docs/ROADMAP.md carried nine table delimiter rows
written `| --- | --- | --- |  |`. GFM requires every delimiter cell to hold
hyphens, and one empty cell makes the whole block stop being a table: Forgejo
(goldmark) and GitHub (cmark-gfm) both rendered those nine tables -- including
the player-facing *Known issues* table -- as a wall of literal pipes for 34
days, because every agent reads the raw file and never the rendered page. A
second symptom in the same family: a raw `|` inside an inline code span in a
table row is a cell separator to the parser, so the row gains a phantom column
and the tail text is silently dropped from the page.

Checks, per table block (header row + delimiter row + body rows):
  1. the delimiter row has one cell per header cell, each holding hyphens;
  2. no body row has a different cell count than the header (an unescaped pipe
     inside a code span is the usual cause);
  3. every table row has a balanced number of inline code fences (an odd count
     makes the renderer turn prose into code).

Usage:
    python tools_pc/check_md_tables.py                 # lint the default set
    python tools_pc/check_md_tables.py <file> ...      # lint specific files
Exit 0 when clean, 1 with the problem list otherwise.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

DEFAULT_FILES = [
    "README.md",
    "docs/ROADMAP.md",
    "docs/porting-notes.md",
    "docs/dev/findings.md",
    "docs/index.md",
    "docs/about.md",
    "docs/modding.md",
    "docs/user-guide.md",
    "docs/building.md",
    "docs/fidelity.md",
    "docs/security.md",
    ".github/release-notes.md",
    "tools_pc/dist/README.md.in",
]

BT = chr(96)
BS = chr(92)
ESC = BS + "|"
# a sentinel for an escaped pipe so it is not mistaken for a cell separator
PH = chr(1)

CELL_RX = re.compile(r"(?<!\\)\|")
DELIM_CELL_RX = re.compile(r"^:?-{2,}:?$")


def split_cells(line: str) -> list[str]:
    """Split a table row into cells, honouring escaped pipes."""
    row = line.strip()
    if row.startswith("|"):
        row = row[1:]
    if row.endswith("|"):
        row = row[:-1]
    return [c.strip() for c in CELL_RX.split(row.replace(ESC, PH))]


def looks_like_row(line: str) -> bool:
    return line.lstrip().startswith("|")


def is_delimiter_row(line: str) -> bool:
    """True if the line is a table delimiter row: pipes, spaces, hyphens and
    optional alignment colons only (an empty cell still counts as a delimiter
    row -- that is exactly the defect check 1 reports)."""
    if not looks_like_row(line):
        return False
    return bool(re.fullmatch(r"\|[\s:|-]+\|", line.strip())) and "-" in line


def lint_file(path: Path) -> list[str]:
    problems: list[str] = []
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    i = 0
    while i < len(lines) - 1:
        if not looks_like_row(lines[i]) or not looks_like_row(lines[i + 1]):
            i += 1
            continue
        header = split_cells(lines[i])
        delim = split_cells(lines[i + 1])
        if not is_delimiter_row(lines[i + 1]):
            i += 1
            continue
        # Found a table starting at lines[i].
        if len(delim) != len(header):
            problems.append(
                f"{path}:{i + 2}: delimiter row has {len(delim)} cells, header has {len(header)}"
            )
        for n, c in enumerate(delim, 1):
            if c == "":
                problems.append(
                    f"{path}:{i + 2}: delimiter cell {n} is empty (GFM needs hyphens in every "
                    "delimiter cell, or the whole table renders as literal pipes)"
                )
        j = i + 2
        while j < len(lines) and looks_like_row(lines[j]):
            cells = split_cells(lines[j])
            if len(cells) != len(header):
                problems.append(
                    f"{path}:{j + 1}: row has {len(cells)} cells, header has "
                    f"{len(header)} (an unescaped | inside a code span splits a column)"
                )
            if lines[j].count(BT) % 2:
                problems.append(
                    f"{path}:{j + 1}: {lines[j].count(BT)} backticks in one row (unbalanced "
                    "inline code span; the renderer will swallow prose as code)"
                )
            j += 1
        i = j if j > i + 1 else i + 2
    return problems


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    names = args if args else DEFAULT_FILES
    all_problems: list[str] = []
    checked = 0
    for name in names:
        p = Path(name)
        if not p.is_absolute():
            p = ROOT / p
        if not p.exists():
            continue
        checked += 1
        for prob in lint_file(p):
            all_problems.append(prob.replace(str(ROOT) + "/", "").replace("\\", "/"))
    if all_problems:
        print(f"md table lint: {len(all_problems)} problem(s) in {checked} file(s)", file=sys.stderr)
        for prob in all_problems:
            print("  " + prob, file=sys.stderr)
        return 1
    print(f"md table lint: clean ({checked} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
