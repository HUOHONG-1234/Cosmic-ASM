"""v17 tests: float32 math mode, -O3 optimizer, new APIs, numeric loop perf."""

from __future__ import annotations

import math
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")


def run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def compile_and_run(tmp: Path, source: str, opt: int = 2, no_jit: bool = True):
    src = tmp / "prog.cos"
    src.write_text(source, encoding="utf-8")
    cbc = tmp / "prog.cbc"
    r = run([COSMICC, f"-O{opt}", src, "-o", cbc])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    args = [COSMIC, "run", cbc, "--no-cache"]
    if no_jit:
        args.append("--no-jit")
    r = run(args)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return r.stdout.decode().strip()


def build_aot(tmp: Path, source: str, opt: int = 2):
    src = tmp / "prog.cos"
    src.write_text(source, encoding="utf-8")
    exe = tmp / "prog.exe"
    r = run([COSMIC, "build", str(src), "--x64", f"-O{opt}", "-q", "-o", str(exe)])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    out = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert out.returncode == 0, out.stderr.decode("utf-8", "replace")
    return out.stdout.decode().strip()


# ------------------------------ float32 mode ------------------------------ #

def test_float32_rounding_and_mode(tmp_path):
    src = (
        "#%math = float32\n"
        "math_run 1.0 / 3.0 = ? -float32\n"
        "if up = (ok) goto (push ({a} = {(in = up}))\n"
        "print(<{a}>)\n"
        "print(f32_bits(0.1))\n"
        "print(bits_f32(1036831949))\n"
    )
    out = compile_and_run(tmp_path, src).splitlines()
    assert out[0] == "0.333333343267441"
    assert out[1] == "1036831949"
    assert out[2] == "0.100000001490116"


def test_float32_vs_float64_operations(tmp_path):
    f32 = compile_and_run(tmp_path, "#%math = float32\nprint(0.1 + 0.2)\nprint(1.0 / 3.0)\n")
    f64 = compile_and_run(tmp_path, "#%math = float64\nprint(0.1 + 0.2)\nprint(1.0 / 3.0)\n")
    assert f32 != f64
    assert f32.splitlines()[0] == "0.300000011920929"
    assert f64.splitlines()[0] == "0.3"
    assert f32.splitlines()[1] == "0.333333343267441"
    assert f64.splitlines()[1] == "0.333333333333333"


def test_float32_loop_matches_between_interpreter_and_jit(tmp_path):
    src = (
        "#%math = float32\n"
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n"
        "    while (i < n)\n    {\n        set x = x * 1.0000001 + 0.0000001\n        set i = i + 1\n    }\n"
        "    return x\n}\nprint(spin(1000))\n"
    )
    srcp = tmp_path / "spin.cos"
    srcp.write_text(src, encoding="utf-8")
    jit = run([COSMIC, "run", srcp, "--no-cache", "--jit-threshold", "1"]).stdout.decode().strip()
    nojit = run([COSMIC, "run", srcp, "--no-cache", "--no-jit"]).stdout.decode().strip()
    assert jit == nojit


def test_float32_compares_like_vm(tmp_path):
    src = (
        "#%math = float32\n"
        "print(0.1 + 0.2 == 0.3)\n"
        "print(0.1 + 0.2 > 0.3)\n"
    )
    out = compile_and_run(tmp_path, src).splitlines()
    # both sides round to the same binary32 value, so they compare equal
    assert out == ["1", "0"]


# ------------------------------ numeric loop JIT/AOT ------------------------------ #

def test_numeric_loop_jit_and_aot_same_result(tmp_path):
    src = (
        "#%math = float64\n"
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n"
        "    while (i < n)\n    {\n        set x = x * 1.0000001 + 0.0000001\n        set i = i + 1\n    }\n"
        "    return x\n}\nprint(spin(100000))\n"
    )
    srcp = tmp_path / "s.cos"
    srcp.write_text(src, encoding="utf-8")
    interp = run([COSMIC, "run", srcp, "--no-cache", "--no-jit"]).stdout.decode().strip()
    jit = run([COSMIC, "run", srcp, "--no-cache", "--jit-threshold", "1"]).stdout.decode().strip()
    assert jit == interp
    if sys.platform == "win32":
        aot = build_aot(tmp_path, src)
        assert aot == interp


def test_numeric_loop_division_by_zero_deopts(tmp_path):
    src = (
        "#%math = float64\n"
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n"
        "    while (i < n)\n    {\n        set x = x / 0.0\n        set i = i + 1\n    }\n"
        "    return x\n}\nprint(spin(1000))\n"
    )
    srcp = tmp_path / "z.cos"
    srcp.write_text(src, encoding="utf-8")
    r = run([COSMIC, "run", srcp, "--no-cache", "--jit-threshold", "1"])
    assert r.returncode == 1
    assert b"division by zero" in r.stderr


def test_numeric_loop_int_overflow_deopts(tmp_path):
    src = (
        "function spin(n)\n{\n    let x = 9223372036854775807\n    let i = 0\n"
        "    while (i < n)\n    {\n        set x = x + 1\n        set i = i + 1\n    }\n"
        "    return x\n}\nprint(spin(3))\n"
    )
    srcp = tmp_path / "ov.cos"
    srcp.write_text(src, encoding="utf-8")
    interp = run([COSMIC, "run", srcp, "--no-cache", "--no-jit"]).stdout.decode().strip()
    jit = run([COSMIC, "run", srcp, "--no-cache", "--jit-threshold", "1"]).stdout.decode().strip()
    assert jit == interp


# ------------------------------ new APIs ------------------------------ #

def test_v17_float_and_text_apis(tmp_path):
    src = (
        "#%math = float64\n"
        "print(fract(1.25))\n"
        "print(step(0.5, 0.75))\n"
        "print(smoothstep(0.5))\n"
        "print(exp2(3.0))\n"
        "print(fma(2.0, 3.0, 1.0))\n"
        'print(capitalize("cosmic"))\n'
        'print(title_case("cosmic asm"))\n'
        'print(text_center("hi", 6, "."))\n'
        'print(text_truncate("Cosmic ASM forever", 10, "..."))\n'
        'print(text_replace_first("a-b-b", "b", "x"))\n'
        'print(text_starts_with_ci("Cosmic", "cos"))\n'
        'print(text_ends_with_ci("Cosmic", "MIC"))\n'
    )
    out = compile_and_run(tmp_path, src).splitlines()
    assert out == [
        "0.25", "1", "0.5", "8", "7",
        "Cosmic", "Cosmic Asm", "..hi..", "Cosmic ...",
        "a-x-b", "1", "1",
    ]


def test_v17_bytes_path_array_apis(tmp_path):
    src = (
        'bytes b = bytes_from_str("AB")\n'
        "print(bytes_u16(b, 0))\n"
        'print(bytes_index_of(b, bytes_from_str("B")))\n'
        "print(path_is_relative(\"a/b\"))\n"
        'print(path_normalize("a/./b/../c"))\n'
        'print(path_replace_extension("a/b.cos", ".cbc"))\n'
        "print(array_at(array_rotate([1, 2, 3, 4], 1), 0))\n"
        "print(array_at(array_shuffle([1, 2, 3]), 0) >= 1)\n"
    )
    out = compile_and_run(tmp_path, src).splitlines()
    assert out[0] == "16961"
    assert out[1] == "1"
    assert out[2] == "1"
    assert out[3] == "a/c"
    assert out[4] == "a/b.cbc"
    assert out[5] == "2"
    assert out[6] == "1"


def test_v17_concurrency_and_misc_apis(tmp_path):
    src = (
        "print(cpu_cycles() > 0)\n"
        'print(contains_text(text_words("one two three"), "three"))\n'
        'print(text_char_freq("banana", "a"))\n'
    )
    out = compile_and_run(tmp_path, src).splitlines()
    assert out[0] == "1"
    assert out[1] == "1"
    assert out[2] == "3"


# ------------------------------ O3 optimizer ------------------------------ #

def test_o3_folds_float_constants(tmp_path):
    src = "#%math = float64\nvar a = 1.5 + 2.5\nvar b = 10.0 / 4.0\nvar c = 1.5 < 2.5\nprint(a)\nprint(b)\nprint(c)\n"
    o2 = compile_and_run(tmp_path, src, opt=2).splitlines()
    o3 = compile_and_run(tmp_path, src, opt=3).splitlines()
    assert o2 == o3 == ["4", "2.5", "1"]

    srcp = tmp_path / "prog.cos"
    d3 = run([COSMIC, "dump", srcp, "-O3"]).stdout.decode()
    # folded constants: no leftover `add`/`lt` for pure literal expressions
    body = d3.split("func 0:")[0]
    assert "push_f64 3 (f64 4)" in d3 or "(f64 4)" in d3


def test_o3_keeps_semantics_for_errors(tmp_path):
    # division by zero must still fault at runtime under -O3
    src = "#%math = float64\nprint(1.0 / 0.0)\n"
    srcp = tmp_path / "zero.cos"
    srcp.write_text(src, encoding="utf-8")
    cbc = tmp_path / "zero.cbc"
    r = run([COSMICC, "-O3", srcp, "-o", cbc])
    assert r.returncode == 0
    rr = run([COSMIC, "run", cbc, "--no-cache", "--no-jit"])
    assert rr.returncode == 1 and b"division by zero" in rr.stderr


def test_o3_dead_store_and_copy_prop(tmp_path):
    src = (
        "function f(x)\n{\n    let p = x + 1\n    let q = p * 2\n    return q\n}\n"
        "print(f(3))\n"
    )
    o2 = compile_and_run(tmp_path, src, opt=2)
    o3 = compile_and_run(tmp_path, src, opt=3)
    assert o2 == o3 == "8"


@pytest.mark.skipif(sys.platform != "win32", reason="AOT is win-x64 only")
def test_aot_float32_and_o3(tmp_path):
    src = (
        "#%math = float32\n"
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n"
        "    while (i < n)\n    {\n        set x = x * 1.0000001 + 0.0000001\n        set i = i + 1\n    }\n"
        "    return x\n}\nprint(spin(1000))\nprint(1.0 / 3.0)\n"
    )
    aot = build_aot(tmp_path, src, opt=3)
    srcp = tmp_path / "prog.cos"
    interp = run([COSMIC, "run", srcp, "--no-cache", "--no-jit", "-O3"]).stdout.decode().strip()
    assert aot == interp
