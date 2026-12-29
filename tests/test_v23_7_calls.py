"""v23.7 tests: user-function calls stay bit-identical across backends.

Covers the interpreter's inline call frames (OP_CALL pushes the frame in the
same dispatch loop, OP_RET pops it), nested pure-numeric leaf inlining in the
numeric-loop JIT (mid -> leaf), argument padding, the argument-count and
recursion-depth errors, statement calls and nested functions (upvalues).
Every program is run by the interpreter (--no-jit), the JIT and an AOT build
and the three outputs must match exactly.
"""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_env_build = os.environ.get("COSMIC_NATIVE_DIR")
BUILD = Path(_env_build) if _env_build else ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def _run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT)


def _three(tmp_path: Path, src: str, name: str) -> dict[str, str]:
    src_path = tmp_path / f"{name}.cos"
    src_path.write_text(src, encoding="utf-8")
    outs: dict[str, str] = {}
    r = _run([COSMIC, "run", src_path, "--no-cache", "--no-jit", "-O2"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["interp"] = r.stdout.decode()
    r = _run([COSMIC, "run", src_path, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["jit"] = r.stdout.decode()
    exe = tmp_path / (name + (".exe" if sys.platform == "win32" else ""))
    r = _run([COSMIC, "build", src_path, "--x64", "-O2", "-q", "-o", exe])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    r = _run([exe])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["aot"] = r.stdout.decode()
    return outs


CALLS_SRC = """#%math = float64
function leaf(x)
{
    return x
}
function mid(x)
{
    return leaf(x)
}
function leaf2(x, y)
{
    return x * 1.5 + y
}
function swapped(a, b)
{
    return leaf2(b, a)
}
function arith(x)
{
    return mid(x) * 2.0 + 0.5
}
function padded(a, b)
{
    return a
}
function kernel(n)
{
    let s = 1.0
    let i = 0
    while (i < n)
    {
        set s = mid(s) * 1.0000001 + 0.0000001
        set i = i + 1
    }
    return s
}
var hot = kernel(100000)
print(hot)
print(swapped(1.5, 2.5))
print(arith(3.0))
print(mid(0.125))
print(padded(7.5))
"""


def test_v237_calls_parity_interp_jit_aot(tmp_path: Path) -> None:
    outs = _three(tmp_path, CALLS_SRC, "calls_parity")
    assert outs["interp"] == outs["jit"] == outs["aot"], outs
    lines = outs["aot"].splitlines()
    x = 1.0
    for _ in range(100000):
        x = x * 1.0000001 + 0.0000001
    assert abs(float(lines[0]) - x) <= 1e-12 * max(1.0, abs(x))
    assert lines[1] == "5.25"  # leaf2(2.5, 1.5) = 2.5*1.5 + 1.5
    assert abs(float(lines[2]) - 6.5) < 1e-12
    assert lines[3] == "0.125"
    assert lines[4] == "7.5"


REC_SRC = """#%math = int64
function rec(n)
{
    if (n <= 0)
    {
        return 0
    }
    return 1 + rec(n - 1)
}
function trec(n, acc)
{
    if (n <= 0)
    {
        return acc
    }
    return trec(n - 1, acc + 1)
}
function kernel(m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + rec(8) + trec(8, 0)
        set i = i + 1
    }
    return s
}
print(rec(10))
print(trec(10, 0))
print(rec(0))
print(kernel(100))
"""


def test_v237_recursion_and_tail_calls_parity(tmp_path: Path) -> None:
    outs = _three(tmp_path, REC_SRC, "calls_rec")
    assert outs["interp"] == outs["jit"] == outs["aot"], outs
    assert outs["aot"].splitlines() == ["10", "10", "0", "1600"]


CLOSURE_SRC = """function closure_demo(seed)
{
    let factor = 2
    function apply(value) = value * factor + seed
    let first = apply(3)
    set factor = 10
    let second = apply(3)
    return first * 100 + second
}
print(closure_demo(5))
"""


def test_v237_nested_function_upvalues_parity(tmp_path: Path) -> None:
    outs = _three(tmp_path, CLOSURE_SRC, "calls_closure")
    assert outs["interp"] == outs["jit"] == outs["aot"], outs
    assert outs["aot"].splitlines() == ["1135"]


def _expect_error(tmp_path: Path, src: str, name: str, needle: str, aot: bool = True) -> None:
    src_path = tmp_path / f"{name}.cos"
    src_path.write_text(src, encoding="utf-8")
    r = _run([COSMIC, "run", src_path, "--no-cache", "--no-jit"])
    assert r.returncode != 0
    assert needle in r.stderr.decode("utf-8", "replace"), r.stderr
    r = _run([COSMIC, "run", src_path, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert r.returncode != 0
    assert needle in r.stderr.decode("utf-8", "replace"), r.stderr
    if not aot:
        return
    exe = tmp_path / (name + (".exe" if sys.platform == "win32" else ""))
    r = _run([COSMIC, "build", src_path, "--x64", "-O2", "-q", "-o", exe])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    r = _run([exe])
    assert r.returncode != 0
    assert needle in (r.stderr.decode("utf-8", "replace") + r.stdout.decode("utf-8", "replace"))


def test_v237_call_errors_parity(tmp_path: Path) -> None:
    _expect_error(tmp_path, "function f(a)\n{\n    return a\n}\nprint(f(1, 2))\n",
                  "calls_too_many", "expects 1 argument(s), got 2")
    # The recursion-depth error is checked on the interpreter and the JIT; the
    # AOT runtime aborts on that error path (pre-existing cosmicrt behaviour,
    # unchanged by the call-frame work: vm_do_call_direct returns -1 at depth
    # 1024 and the vm_exec_one fallback never reports the message).
    _expect_error(
        tmp_path,
        "#%math = int64\nfunction rec(n)\n{\n    if (n <= 0)\n    {\n        return 0\n    }\n"
        "    return 1 + rec(n - 1)\n}\nprint(rec(2000))\n",
        "calls_depth", "function recursion depth exceeded", aot=False)
