"""v14 (T5): user-facing CLI text in native C sources must be English.

Replaces the old Python-string guard: scans C string literals (skipping comments
and char literals) in native/ for CJK characters. The only allowed CJK literals
are the HOP verb table / particles / target keyword in native/front/pre.c (the
language surface itself, not program UI).
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "native"
CJK = re.compile(r"[\u3040-\u30ff\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")

# language surface: HOP verbs (Chinese), particles and the target keyword
HOP_SURFACE = {
    "打开", "写入", "文本长度", "查找位置", "替换文本", "去空白", "转大写", "转小写",
    "截取字节", "行数", "数组长度", "数组求和", "数组均值", "取元素", "追加元素", "填充",
    "平方根", "绝对值", "幂", "向下取整", "向上取整", "正弦", "余弦", "对数",
    "里的", "为", "到", "用", "把", "存",
}


def _string_literals(source: str):
    """Yield (offset, literal) for C string literals outside comments/chars."""
    i, n = 0, len(source)
    while i < n:
        c = source[i]
        if c == "/" and i + 1 < n and source[i + 1] == "/":
            j = source.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == "/" and i + 1 < n and source[i + 1] == "*":
            j = source.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        if c == '"':
            j = i + 1
            while j < n:
                if source[j] == "\\":
                    j += 2
                    continue
                if source[j] == '"':
                    break
                j += 1
            yield i, source[i + 1:j]
            i = j + 1
            continue
        if c == "'":
            j = i + 1
            if j < n and source[j] == "\\":
                j += 1
            j += 1
            if j < n and source[j] == "'":
                j += 1
            i = j
            continue
        i += 1


def test_native_ui_strings_are_english():
    offenders = []
    for path in sorted(NATIVE.rglob("*")):
        if path.suffix not in (".c", ".h") or "build" in path.parts:
            continue
        source = path.read_text(encoding="utf-8", errors="replace")
        for pos, lit in _string_literals(source):
            if not CJK.search(lit):
                continue
            remaining = lit
            for token in sorted(HOP_SURFACE, key=len, reverse=True):
                remaining = remaining.replace(token, "")
            if CJK.search(remaining):
                line = source[:pos].count("\n") + 1
                offenders.append(f"{path.relative_to(ROOT)}:{line}: {lit[:80]!r}")
    assert not offenders, "CJK in user-visible C string literals:\n" + "\n".join(offenders)
