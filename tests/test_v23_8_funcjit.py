"""v23.8 tests: native compilation of pure numeric functions (funcjit).

A function that only uses int64 arithmetic, comparisons, jumps, returns and
calls to other compiled functions is compiled to real native code (`call`/`ret`),
including self tail recursion (loop) and `C + self(n - 1)` accumulators.  Every
program is run by the interpreter with funcjit disabled, the interpreter with
funcjit enabled, the JIT and an AOT build; all four outputs must match exactly.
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


def _run(cmd, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT, env=env)


def _env(funcjit: bool) -> dict:
    env = dict(os.environ)
    env["COSMIC_FUNCJIT"] = "1" if funcjit else "0"
    return env


def _four(tmp_path: Path, src: str, name: str) -> dict[str, str]:
    src_path = tmp_path / f"{name}.cos"
    src_path.write_text(src, encoding="utf-8")
    outs: dict[str, str] = {}
    r = _run([COSMIC, "run", src_path, "--no-cache", "--no-jit", "-O2"], env=_env(False))
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["interp"] = r.stdout.decode()
    r = _run([COSMIC, "run", src_path, "--no-cache", "--no-jit", "-O2"], env=_env(True))
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["funcjit"] = r.stdout.decode()
    r = _run([COSMIC, "run", src_path, "--no-cache", "--jit-threshold", "1", "-O2"], env=_env(True))
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["jit"] = r.stdout.decode()
    exe = tmp_path / (name + (".exe" if sys.platform == "win32" else ""))
    r = _run([COSMIC, "build", src_path, "--x64", "-O2", "-q", "-o", exe])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    r = _run([exe], env=_env(True))
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    outs["aot"] = r.stdout.decode()
    return outs


def _assert_same(outs: dict[str, str]):
    base = outs["interp"]
    for key, value in outs.items():
        assert value == base, f"{key} output differs from the interpreter:\n{value!r}\n{base!r}"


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
function kernel_rec(m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + rec(9)
        set i = i + 1
    }
    return s
}
function kernel_trec(m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + trec(11, 5)
        set i = i + 1
    }
    return s
}
print(rec(0))
print(rec(1))
print(rec(9))
print(rec(40))
print(trec(0, 7))
print(trec(11, 5))
print(kernel_rec(500))
print(kernel_trec(500))
"""


def test_recursion_and_loops_match(tmp_path):
    _assert_same(_four(tmp_path, REC_SRC, "rec"))


# mutual recursion exercises the call-site depth check of the second callee
MUTUAL_SRC = """#%math = int64
function is_even(n)
{
    if (n <= 0)
    {
        return 1
    }
    return is_odd(n - 1)
}
function is_odd(n)
{
    if (n <= 0)
    {
        return 0
    }
    return is_even(n - 1)
}
function kernel(m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + is_even(12)
        set s = s + is_odd(7)
        set i = i + 1
    }
    return s
}
print(is_even(0))
print(is_even(7))
print(is_odd(12))
print(kernel(100))
"""


def test_mutual_recursion_matches(tmp_path):
    _assert_same(_four(tmp_path, MUTUAL_SRC, "mutual"))


# int64 overflow must fall back to the interpreter's bigint promotion
OVERFLOW_SRC = """#%math = int64
function bump(n, s)
{
    if (n <= 0)
    {
        return s
    }
    return bump(n - 1, s + 1)
}
function kernel(v, m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + bump(3, v)
        set i = i + 1
    }
    return s
}
print(kernel(9223372036854775806, 2))
print(kernel(10, 3))
"""


def test_int_overflow_falls_back(tmp_path):
    _assert_same(_four(tmp_path, OVERFLOW_SRC, "overflow"))


# float64 bodies are either compiled or left to the interpreter, never wrong
FLOAT_SRC = """#%math = float64
function scale(x)
{
    return x * 2.0
}
function fmod_rec(n, x)
{
    if (n <= 0)
    {
        return x
    }
    return fmod_rec(n - 1, x * 1.5)
}
function kernel(m, x)
{
    let s = x
    let i = 0
    while (i < m)
    {
        set s = s + fmod_rec(5, x)
        set i = i + 1
    }
    return s
}
print(scale(1.25))
print(fmod_rec(6, 2.0))
print(kernel(50, 0.5))
print(kernel(50, 0.0 - 0.0))
"""


def test_float64_fallback_matches(tmp_path):
    _assert_same(_four(tmp_path, FLOAT_SRC, "floats"))


# functions outside the numeric subset keep running in the interpreter
NONELIGIBLE_SRC = """#%math = int64
function with_array(n, a)
{
    let s = 0
    let i = 0
    while (i < n)
    {
        set s = s + a[i]
        set i = i + 1
    }
    return s
}
function with_div(n)
{
    if (n <= 0)
    {
        return 1
    }
    return n / 2
}
function with_print(n)
{
    print(n)
    return n
}
function kernel(m, a)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + with_array(4, a)
        set i = i + 1
    }
    return s
}
var a = [1, 2, 3, 4]
print(with_div(9))
print(with_print(1))
print(kernel(20, a))
"""


def test_non_numeric_functions_stay_interpreted(tmp_path):
    _assert_same(_four(tmp_path, NONELIGIBLE_SRC, "noneligible"))


DEPTH_SRC = """#%math = int64
function rec(n)
{
    if (n <= 0)
    {
        return 0
    }
    return 1 + rec(n - 1)
}
print(rec(100))
print(rec(2000))
"""


def test_depth_limit_error_matches(tmp_path):
    src_path = tmp_path / "depth.cos"
    src_path.write_text(DEPTH_SRC, encoding="utf-8")
    msgs = {}
    for key, args, env in (
        ("interp", ["run", src_path, "--no-cache", "--no-jit", "-O2"], _env(False)),
        ("funcjit", ["run", src_path, "--no-cache", "--no-jit", "-O2"], _env(True)),
        ("jit", ["run", src_path, "--no-cache", "--jit-threshold", "1", "-O2"], _env(True)),
    ):
        r = _run([COSMIC] + args, env=env)
        msgs[key] = (r.returncode, r.stdout.decode(), r.stderr.decode())
    exe = tmp_path / ("depth" + (".exe" if sys.platform == "win32" else ""))
    r = _run([COSMIC, "build", src_path, "--x64", "-O2", "-q", "-o", exe])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    r = _run([exe], env=_env(True))
    msgs["aot"] = (r.returncode, r.stdout.decode(), r.stderr.decode())
    base = msgs["interp"]
    assert base[0] != 0 and "recursion depth exceeded" in base[2]
    for key, value in msgs.items():
        assert value[0] == base[0], f"{key} exit code differs"
        assert value[1] == base[1], f"{key} stdout differs"
        assert "recursion depth exceeded" in value[2], f"{key} missing depth error: {value[2]!r}"
        want = [ln for ln in base[2].splitlines() if "line " in ln][0]
        want = want[want.index("line ") :]
        assert want in value[2], f"{key} error line differs: {value[2]!r} vs {want!r}"


# argument values that depend on the loop bound (no constant folding possible)
def test_accumulator_guard_boundaries(tmp_path):
    src = """#%math = int64
function rec(n)
{
    if (n <= 0)
    {
        return 0
    }
    return 1 + rec(n - 1)
}
extension = 0
function kernel(n, m)
{
    let s = 0
    let i = 0
    while (i < m)
    {
        set s = s + rec(n)
        set i = i + 1
    }
    return s
}
print(kernel(1, 5))
print(kernel(2, 5))
print(kernel(17, 3))
print(kernel(1023, 1))
print(kernel(1024, 1))
"""
    # kernel(1024) must fail exactly like the interpreter (depth limit)
    src_path = tmp_path / "edge.cos"
    src_path.write_text(src.replace("extension = 0\n", ""), encoding="utf-8")
    msgs = {}
    for key, env in (("interp", _env(False)), ("funcjit", _env(True))):
        r = _run([COSMIC, "run", src_path, "--no-cache", "--no-jit", "-O2"], env=env)
        msgs[key] = (r.returncode, r.stdout.decode(), r.stderr.decode())
    assert msgs["interp"][0] != 0 and "recursion depth exceeded" in msgs["interp"][2]
    assert msgs["funcjit"][0] == msgs["interp"][0]
    assert msgs["funcjit"][1] == msgs["interp"][1]
    assert msgs["funcjit"][2] == msgs["interp"][2]


def test_identity_and_discarded_calls(tmp_path):
    src = """#%math = float64
function leaf(x)
{
    return x
}
function mid(x)
{
    return leaf(x)
}
function heavy(x)
{
    return x * 1.0000001 + 0.0000001
}
function kernel(n, x)
{
    let s = x
    let i = 0
    while (i < n)
    {
        set s = leaf(s)
        set s = mid(s)
        heavy(s)
        set i = i + 1
    }
    return s
}
print(kernel(1000, 1.25))
print(kernel(1000, 0.0 - 0.0))
var inf = 1e308 * 10.0
var nan = inf - inf
print(kernel(10, nan))
print(kernel(10, inf))
"""
    _assert_same(_four(tmp_path, src, "identity"))
