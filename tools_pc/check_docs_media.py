#!/usr/bin/env python3
"""check_docs_media.py — media sizing and page-weight lint for the tracked docs.

Why this exists (D1241 / D1242 media pass): four GIFs in docs/modding.md and the
README hero were given HTML widths *larger than the files' own pixel size*, so
every viewer saw an upscaled, soft image, and one page had accumulated 21 MB of
GIF footage without anyone noticing (GitHub Pages loads the whole thing). Both
defects are invisible when you read the markdown, which is how these docs are
maintained.

Checks:
  1. every image referenced by a doc exists in the tree;
  2. a numeric `width=` must not exceed the file's native pixel width
     (upscaling is how a crisp capture becomes a blurry one on the page);
  3. per page, the total bytes of animated media (GIFs) referenced must stay
     under ANIMATED_BUDGET (12 MB) -- the front page is already at 11.3 MB.

PIL is used for image dimensions; without it the budget and existence checks
still run and the sizing check reports SKIP.

Usage:
    python tools_pc/check_docs_media.py                 # lint the default set
    python tools_pc/check_docs_media.py --budget-mb 12  # override the budget
    python tools_pc/check_docs_media.py <file> ...      # lint specific files
Exit 0 when clean, 1 with the problem list otherwise.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

DEFAULT_FILES = [
    "README.md",
    "docs/index.md",
    "docs/modding.md",
    "docs/user-guide.md",
    "docs/about.md",
    "docs/building.md",
    "docs/fidelity.md",
    "docs/security.md",
    ".github/release-notes.md",
    "tools_pc/dist/README.md.in",
]

ANIMATED_BUDGET = 12 * 1024 * 1024

IMG_RX = re.compile(r'<img[^>]*?src="([^"]+)"[^>]*?>|!\[[^\]]*\]\(([^)]+)\)')
WIDTH_RX = re.compile(r'width="(\d+)"')

try:
    from PIL import Image
except Exception:
    Image = None


def resolve(ref: str, doc: Path) -> Path | None:
    """Resolve a markdown image reference the way GitHub/Forgejo would."""
    ref = ref.split("?")[0]
    if re.match(r"^[a-z]+://", ref):
        # A raw/<tag>/docs/... link (the release notes header images) is the same
        # asset served inline by GitHub, so budget it against the local file.
        m = re.match(r"^https?://[^/]+/[^/]+/[^/]+/raw/[^/]+/(.+)$", ref)
        if m:
            cand = ROOT / m.group(1)
            return cand if cand.exists() else cand
        return None
    if ref.startswith("/"):
        cand = ROOT / ref.lstrip("/")
    else:
        cand = (doc.parent / ref)
        if not cand.exists():
            cand = ROOT / ref
        if not cand.exists() and doc.parent.name == "docs":
            cand = ROOT / "docs" / ref
    return cand if cand.exists() else cand   # caller reports non-existent


def native_width(p: Path) -> tuple[int, int, bool] | None:
    """Pixel size + is-animated, from PIL when present and from the file header
    otherwise (so the check stays real on a CI runner with no Pillow)."""
    if Image is not None:
        try:
            with Image.open(p) as im:
                return im.size[0], im.size[1], (getattr(im, "n_frames", 1) > 1)
        except Exception:
            pass
    data = p.read_bytes()
    try:
        if data[:6] in (b"GIF87a", b"GIF89a"):
            w = int.from_bytes(data[6:8], "little")
            h = int.from_bytes(data[8:10], "little")
            return w, h, data.count(b"\x21\xf9") > 1
        if data[:8] == b"\x89PNG\r\n\x1a\n":
            w = int.from_bytes(data[16:20], "big")
            h = int.from_bytes(data[20:24], "big")
            return w, h, False
        if data[:2] == b"\xff\xd8":
            i = 2
            while i < len(data) - 9:
                if data[i] != 0xFF:
                    i += 1
                    continue
                marker = data[i + 1]
                if marker in (0xC0, 0xC1, 0xC2, 0xC3):
                    h = int.from_bytes(data[i + 5:i + 7], "big")
                    w = int.from_bytes(data[i + 7:i + 9], "big")
                    return w, h, False
                seg = int.from_bytes(data[i + 2:i + 4], "big")
                i += 2 + seg
    except Exception:
        return None
    return None


def lint_doc(doc: Path) -> list[str]:
    problems: list[str] = []
    text = doc.read_text(encoding="utf-8", errors="replace")
    animated = 0
    for m in IMG_RX.finditer(text):
        ref = m.group(1) or m.group(2)
        tag = m.group(0)
        if re.match(r"^[a-z]+://", ref) and resolve(ref, doc) is None:
            continue                       # external link, not our asset
        p = resolve(ref, doc)
        if p is None or not p.exists():
            problems.append(f"{doc}: referenced media not in the tree: {ref}")
            continue
        size = p.stat().st_size
        dims = native_width(p)
        if dims is None:
            continue
        w, h, is_anim = dims
        if is_anim:
            animated += size
        attr = WIDTH_RX.search(tag)
        if attr:
            shown = int(attr.group(1))
            if shown > w:
                problems.append(
                    f"{doc}: {ref} is {w}x{h} but displayed at width={shown} "
                    f"(upscaled {shown / w:.2f}x -- the render is soft)"
                )
    if animated > ANIMATED_BUDGET:
        problems.append(
            f"{doc}: {animated // 1024 // 1024} MB of GIF footage on one page, "
            f"over the {ANIMATED_BUDGET // 1024 // 1024} MB budget"
        )
    return problems


def main() -> int:
    argv = sys.argv[1:]
    for i, a in enumerate(argv):
        if a == "--budget-mb" and i + 1 < len(argv):
            globals()["ANIMATED_BUDGET"] = int(float(argv[i + 1]) * 1024 * 1024)
    args = [a for i, a in enumerate(argv)
            if not a.startswith("--") and argv[i - 1] != "--budget-mb"]
    names = args if args else DEFAULT_FILES
    problems: list[str] = []
    checked = 0
    for name in names:
        p = Path(name)
        if not p.is_absolute():
            p = ROOT / p
        if not p.exists():
            continue
        checked += 1
        problems += lint_doc(p)
    if problems:
        print(f"media lint: {len(problems)} problem(s) in {checked} file(s)", file=sys.stderr)
        for pr in problems:
            print("  " + str(pr).replace(str(ROOT) + "/", "").replace("\\", "/"), file=sys.stderr)
        return 1
    note = "" if Image else " (PIL missing: sizing checks skipped)"
    print(f"media lint: clean ({checked} files){note}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
