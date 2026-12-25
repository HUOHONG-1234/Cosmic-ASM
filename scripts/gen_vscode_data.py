#!/usr/bin/env python3
"""Generate VS Code extension data tables from the compiler sources.

Outputs:
  editors/vscode/data/builtins.json             builtin name + short doc/signature
  editors/vscode/syntaxes/builtins.tmLanguage.json  injection grammar highlighting builtins

Run after touching native/vm/builtins.c (the extension's completion list and
syntax highlighting stay in sync with the VM). Standard library only.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILTINS_C = ROOT / "native" / "vm" / "builtins.c"
OUT_DIR = ROOT / "editors" / "vscode"
BUILTINS_JSON = OUT_DIR / "data" / "builtins.json"
GRAMMAR_JSON = OUT_DIR / "syntaxes" / "builtins.tmLanguage.json"

# Curated signatures / summaries for the builtins people reach for most; the
# rest still get completion + highlighting from the name list alone.
DOCS = {
    "abs": ("abs(x)", "Absolute value."),
    "acos": ("acos(x)", "Arc cosine (radians)."),
    "asin": ("asin(x)", "Arc sine (radians)."),
    "atan": ("atan(x)", "Arc tangent (radians)."),
    "atan2": ("atan2(y, x)", "Two-argument arc tangent."),
    "args_at": ("args_at(i)", "Program argument i (0-based) as text."),
    "args_count": ("args_count()", "Number of program arguments."),
    "array_at": ("array_at(a, i)", "Element i of array a."),
    "array_concat": ("array_concat(a, b)", "Concatenate two arrays."),
    "array_count": ("array_count(a)", "Element count."),
    "array_fill": ("array_fill(n, v)", "Array of n copies of v."),
    "array_first": ("array_first(a)", "First element."),
    "array_last": ("array_last(a)", "Last element."),
    "array_len": ("array_len(a)", "Number of elements."),
    "array_max_index": ("array_max_index(a)", "Index of the largest element."),
    "array_min_index": ("array_min_index(a)", "Index of the smallest element."),
    "array_pop": ("array_pop(a)", "Remove and return the last element."),
    "array_product": ("array_product(a)", "Product of all elements."),
    "array_push": ("array_push(a, v)", "Append v to array a."),
    "array_range": ("array_range(start, end)", "Half-open range of integers."),
    "array_set": ("array_set(a, i, v)", "Store v at index i."),
    "array_slice": ("array_slice(a, start, end)", "Sub-array [start, end)."),
    "array_sum": ("array_sum(a)", "Sum of all elements."),
    "array_unique": ("array_unique(a)", "Drop duplicate elements."),
    "bytes_alloc": ("bytes_alloc(n)", "Allocate n zero bytes."),
    "bytes_append": ("bytes_append(b, x)", "Append a byte to a byte array."),
    "bytes_concat": ("bytes_concat(a, b)", "Concatenate two byte arrays."),
    "bytes_from_str": ("bytes_from_str(s)", "UTF-8 bytes of a text."),
    "bytes_get": ("bytes_get(b, i)", "Byte at index i."),
    "bytes_len": ("bytes_len(b)", "Byte count."),
    "bytes_set": ("bytes_set(b, i, v)", "Store a byte."),
    "ceil": ("ceil(x)", "Round up."),
    "cos": ("cos(x)", "Cosine (radians)."),
    "exp": ("exp(x)", "e^x."),
    "floor": ("floor(x)", "Round down."),
    "log": ("log(x)", "Natural logarithm."),
    "log10": ("log10(x)", "Base-10 logarithm."),
    "matrix_at": ("matrix_at(m, r, c)", "Element of a matrix."),
    "matrix_identity": ("matrix_identity(n)", "n x n identity matrix."),
    "matrix_mul": ("matrix_mul(a, b)", "Matrix product."),
    "max": ("max(a, b, ...)", "Largest argument."),
    "min": ("min(a, b, ...)", "Smallest argument."),
    "pow": ("pow(x, y)", "x raised to y."),
    "print": ("print(v)", "Print a value to stdout."),
    "random": ("random()", "Uniform random number in [0, 1)."),
    "sin": ("sin(x)", "Sine (radians)."),
    "sqrt": ("sqrt(x)", "Square root."),
    "tan": ("tan(x)", "Tangent (radians)."),
    "text_concat": ("text_concat(a, b)", "Concatenate two texts."),
    "text_join": ("text_join(array, sep)", "Join an array of values with sep."),
    "text_len": ("text_len(s)", "Length of a text in characters."),
    "text_slice": ("text_slice(s, start, end)", "Substring [start, end)."),
    "to_number": ("to_number(s)", "Parse a text as a number."),
    "to_text": ("to_text(v)", "Format a value as text."),
    "gui_get": ("gui_get(id)", "Read a .cgui control value."),
    "gui_set": ("gui_set(id, text)", "Update a .cgui control."),
    "key_pressed": ("key_pressed(key)", "Non-blocking key press test (GUI games)."),
    "time_now": ("time_now()", "Seconds since the epoch."),
    "sleep": ("sleep(ms)", "Sleep for the given number of milliseconds."),
}


def parse_builtins() -> list[str]:
    text = BUILTINS_C.read_text(encoding="utf-8")
    start = text.find("static const Builtin BUILTINS[]")
    if start < 0:
        raise SystemExit("builtins.c: BUILTINS table not found")
    end = text.find("};", start)
    table = text[start:end]
    names = re.findall(r'\{"([A-Za-z_][A-Za-z0-9_]*)"\s*,', table)
    return sorted(set(names))


def main() -> int:
    names = parse_builtins()
    if not names:
        print("no builtins parsed", file=sys.stderr)
        return 1

    entries = []
    for n in names:
        sig, doc = DOCS.get(n, ("", ""))
        entries.append({"name": n, "signature": sig, "doc": doc})

    BUILTINS_JSON.parent.mkdir(parents=True, exist_ok=True)
    BUILTINS_JSON.write_text(
        json.dumps({"generated_by": "scripts/gen_vscode_data.py", "builtins": entries}, indent=1) + "\n",
        encoding="utf-8",
    )

    alt = "|".join(re.escape(n) for n in names)
    grammar = {
        "scopeName": "cosmic.builtins.injection",
        "injectionSelector": "L:source.cosmic -comment -string",
        "patterns": [
            {"name": "support.function.builtin.cosmic", "match": rf"\b(?:{alt})\b(?=\s|\()"}
        ],
    }
    GRAMMAR_JSON.parent.mkdir(parents=True, exist_ok=True)
    GRAMMAR_JSON.write_text(json.dumps(grammar, indent=1) + "\n", encoding="utf-8")

    print(f"gen_vscode_data: {len(names)} builtins -> {BUILTINS_JSON.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
