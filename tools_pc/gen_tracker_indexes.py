#!/usr/bin/env python3
"""Generate lookup indexes for the two mega-docs that have no Dxx label.

  docs/ROADMAP.md        -> docs/dev/roadmap-index.csv
  docs/porting-notes.md  -> docs/dev/porting-notes-index.csv

Agentic speed-ups (same convention as tools_pc/gen_findings_index.py /
findings-index.csv): agents should GREP these CSVs to pick which section or
row to actually read, instead of linear-reading a 150-200 KB doc.

  roadmap-index.csv      : section,item,status,status_raw,refs
      One row per table row in ROADMAP.md's tracker tables. `status` is a
      short bucket (OPEN / FIXED / PARTIAL / VERIFY / PARKED / DECIDED /
      CLOSED / OTHER); `status_raw` and `refs` are kept verbatim.

  porting-notes-index.csv: label,heading,first_sentence
      One row per ##/### entry in porting-notes.md. The heading IS the
      one-liner (the doc is terse by design); `first_sentence` adds the
      symptom/cause lead-in. Labels are section tokens (A, C2, D28, E,
      A-dup...) or the (Dxx) the heading cites, so `grep D419` finds the
      entry.

Heuristic parsers: both docs are maintained in stable shapes (ROADMAP
tables with a Status/Refs column; porting-notes ##/### entries), but treat
the output as an index, never as authoritative.

Usage:
    python tools_pc/gen_tracker_indexes.py             # write both CSVs
    python tools_pc/gen_tracker_indexes.py --check     # exit 1 if either is stale
    python tools_pc/gen_tracker_indexes.py --stdout    # print, don't write
"""
from __future__ import annotations

import csv
import io
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

ROADMAP = ROOT / "docs" / "ROADMAP.md"
PORTNOTES = ROOT / "docs" / "porting-notes.md"
OUT_ROADMAP = ROOT / "docs" / "dev" / "roadmap-index.csv"
OUT_PORTNOTES = ROOT / "docs" / "dev" / "porting-notes-index.csv"

FIRST_SENT_MAX = 160

# --------------------------------------------------------------------- ROADMAP

STATUS_BUCKET = [
    (re.compile(r"^fixed\b", re.I), "FIXED"),
    (re.compile(r"^closed\b", re.I), "CLOSED"),
    (re.compile(r"^partial\b", re.I), "PARTIAL"),
    (re.compile(r"^verify\b", re.I), "VERIFY"),
    (re.compile(r"^parked\b", re.I), "PARKED"),
    (re.compile(r"^decided\b", re.I), "DECIDED"),
    (re.compile(r"^open\b", re.I), "OPEN"),
]


def status_bucket(raw: str) -> str:
    for rx, name in STATUS_BUCKET:
        if rx.search(raw.strip()):
            return name
    return "OTHER"


def split_row(line: str) -> list[str]:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def is_separator(cells: list[str]) -> bool:
    filled = [c for c in cells if c != ""]
    return bool(filled) and all(re.fullmatch(r":?-{2,}:?", c) for c in filled)


def section_slug(heading: str) -> str:
    h = heading.lstrip("# ").strip()
    m = re.match(r"^(\d+[a-d]?)\.\s*(.*)", h)
    if m:
        return f"S{m.group(1)}"
    return h[:40]


def gen_roadmap_index(text: str) -> str:
    out = io.StringIO()
    # D1121: LF line endings, matching gen_findings_index.py and .gitattributes
    # (eol=lf). csv.writer's default "\r\n" made a freshly regenerated CSV differ
    # from the committed one by line endings alone, so --check reported a false STALE.
    w = csv.writer(out, lineterminator="\n")
    w.writerow(["section", "item", "status", "status_raw", "refs"])
    section = "(top)"
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.startswith("## "):
            section = section_slug(line)
            continue
        if not line.startswith("|"):
            continue
        cells = split_row(line)
        if is_separator(cells):
            continue
        # the row directly above a |---| separator is the table header
        if i + 1 < len(lines) and lines[i + 1].startswith("|") and is_separator(split_row(lines[i + 1])):
            header = [c.lower() for c in cells]
            if "issue" in header:  # Known issues table: no Status column
                continue
            continue
        item = re.sub(r"\*\*", "", cells[0])
        raw_status = cells[1] if len(cells) > 1 else ""
        refs = cells[2] if len(cells) > 2 else ""
        # Known-issues rows: columns are Issue | Impact | Workaround | Tracking
        if section == "Known issues" and len(cells) > 3:
            raw_status, refs = cells[1], cells[3]
        w.writerow([section, item, status_bucket(raw_status), raw_status, refs])
    return out.getvalue()


# ------------------------------------------------------------ PORTING NOTES

HEADING_RE = re.compile(r"^(##|###)\s+(.*)$")
DXX_IN_HEADING = re.compile(r"\b(D\d{2,4})\b")
SECTION_TOKEN = re.compile(r"^([A-Z]\d{0,2}|[A-Z][a-z]?(?:[-–][A-Za-z]+)?)\.\s")


def first_sentence(paras: list[str]) -> str:
    for p in paras:
        s = " ".join(p.split())
        if not s:
            continue
        cut = re.search(r"(?<=[.!?])\s+(?=[A-Z`\"(])", s)
        if cut:
            s = s[: cut.end()]
        return s[:FIRST_SENT_MAX]
    return ""


def entry_label(heading: str) -> str:
    m = DXX_IN_HEADING.search(heading)
    if m:
        return m.group(1)
    m = SECTION_TOKEN.match(heading)
    if m:
        return m.group(1)
    return heading[:24]


def gen_portnotes_index(text: str) -> str:
    lines = text.splitlines()
    out = io.StringIO()
    w = csv.writer(out, lineterminator="\n")   # D1121: see gen_roadmap_index
    w.writerow(["label", "heading", "first_sentence"])
    i = 0
    while i < len(lines):
        m = HEADING_RE.match(lines[i])
        if not m:
            i += 1
            continue
        title = m.group(2).strip()
        if title.startswith(("Contents", "Porting notes:")):
            i += 1
            continue
        j = i + 1
        paras: list[str] = []
        while j < len(lines) and not HEADING_RE.match(lines[j]):
            if lines[j].strip():
                paras.append(lines[j].strip())
            j += 1
        w.writerow([entry_label(title), title, first_sentence(paras)])
        i = j
    return out.getvalue()


# ----------------------------------------------------------------------- main

HEADER = "# GENERATED by tools_pc/gen_tracker_indexes.py -- do not hand-edit.\n"
HEADER_ROADMAP = (
    HEADER + "# Grep this to pick which ROADMAP.md section/row to read; it is not authoritative.\n"
)
HEADER_PORTNOTES = (
    HEADER + "# Grep this to pick which porting-notes.md entry to read; it is not authoritative.\n"
)


def main() -> int:
    stdout = "--stdout" in sys.argv
    check = "--check" in sys.argv

    pairs = [
        (ROADMAP, gen_roadmap_index, OUT_ROADMAP, HEADER_ROADMAP),
        (PORTNOTES, gen_portnotes_index, OUT_PORTNOTES, HEADER_PORTNOTES),
    ]
    stale = []
    for src, gen, out, header in pairs:
        want = (header + gen(src.read_text(encoding="utf-8"))).encode("utf-8")
        if stdout:
            print(f"# ---- {out.name} ----")
            print(want.decode("utf-8"), end="")
        elif check:
            if not out.exists() or out.read_bytes() != want:
                stale.append(out.name)
        else:
            out.write_bytes(want)
            print(f"wrote {out.relative_to(ROOT)}")

    if check:
        if stale:
            print("STALE: " + ", ".join(stale) + " (run without --check to regenerate)", file=sys.stderr)
            return 1
        print("indexes current")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
