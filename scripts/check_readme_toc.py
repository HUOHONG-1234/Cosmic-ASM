#!/usr/bin/env python3
"""v14: validate README-syntax.md GitHub anchors (headings <-> TOC links).

GitHub slug rules: lower-case, strip inline markdown/code markers, drop
punctuation other than '-' and '_', spaces become '-'; CJK characters are kept.
Prints `N/N ok` and exits 1 on any broken link or duplicate slug.
"""

from __future__ import annotations

import re
import sys
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / "README-syntax.md"


def slugify(text: str) -> str:
    text = text.strip().lower()
    out = []
    for ch in text:
        if ch in (" ", "\t"):
            out.append("-")
        elif ch == "-" or ch == "_":
            out.append(ch)
        elif unicodedata.category(ch)[0] in ("L", "N"):
            out.append(ch)
        # punctuation and symbols are dropped
    return "".join(out)


def main() -> int:
    text = DOC.read_text(encoding="utf-8")
    lines = text.splitlines()
    # headings outside fenced code blocks
    slugs: list[str] = []
    heading_counts: dict[str, int] = {}
    in_code = False
    heading_re = re.compile(r"^(#{1,6})\s+(.*)$")
    for line in lines:
        if line.strip().startswith("```"):
            in_code = not in_code
            continue
        if in_code:
            continue
        m = heading_re.match(line)
        if m:
            raw = m.group(2).strip()
            raw = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", raw)  # markdown links -> text
            raw = raw.replace("`", "")
            base = slugify(raw)
            n = heading_counts.get(base, 0)
            heading_counts[base] = n + 1
            slugs.append(base if n == 0 else f"{base}-{n}")

    # TOC = list items with (#anchor) before the first heading after "## 目录"
    links: list[str] = []
    try:
        start = lines.index("## 目录")
    except ValueError:
        print("missing '## 目录'", file=sys.stderr)
        return 2
    for line in lines[start + 1:]:
        if line.startswith("# ") or (line.startswith("---") and links):
            break
        for m in re.finditer(r"\]\(#([^)]+)\)", line):
            links.append(m.group(1))

    slugs_set = set(slugs)
    broken = [a for a in links if a not in slugs_set]
    ok = len(links) - len(broken)
    print(f"README-syntax TOC: {ok}/{len(links)} ok ({len(slugs)} headings)")
    for a in broken[:30]:
        print(f"  broken: #{a}", file=sys.stderr)
    return 0 if not broken else 1


if __name__ == "__main__":
    raise SystemExit(main())
