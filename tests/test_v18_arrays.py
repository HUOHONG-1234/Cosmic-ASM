"""v18 tests: array index syntax (a[i], set a[i] = v), VM/intern semantics."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")
ITERS = 3000


def run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def make_prog(tmp: Path, source: str, name: str = "prog") -> Path:
    src = tmp / f"{name}.cos"
    src.write_text(source, encoding="utf-8")
    return src


def run_vm(tmp: Path, source: str, opt: int = 2, extra: list[str] | None = None):
    src = make_prog(tmp, source)
    cbc = tmp / "prog.cbc"
    r = run([COSMICC, f"-O{opt}", src, "-o", cbc])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    args = [COSMIC, "run", str(cbc), "--no-cache"] + (extra or [])
    return run(args)


def run_aot(tmp: Path, source: str, opt: int = 2):
    src = make_prog(tmp, source)
    exe = tmp / "prog.exe"
    r = run([COSMIC, "build", str(src), "--x64", f"-O{opt}", "-q", "-o", str(exe)])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return subprocess.run([str(exe)], capture_output=True, cwd=ROOT)


PROG = """function sum_to(n)
{
    let a = [1.0, 2.0, 3.0, 4.0]
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + a[i]
        set i = i + 1
    }
    return s
}
print(sum_to(4))
print(sum_to(1))
print(sum_to(0))
"""


def test_array_index_read_write(tmp_path):
    src = (
        "function f()\n"
        "{\n"
        "    let a = [1, 2, 3]\n"
        "    let x = a[0]\n"
        "    let y = a[2]\n"
        "    set a[1] = 9\n"
        "    return x + y * 100 + a[1] * 10000 + array_sum(a) * 1000000\n"
        "}\n"
        "print(f())\n"
        "array g = [1, 2, 3]\n"
        "print(g[0])\n"
        "print(g[2])\n"
    )
    r = run_vm(tmp_path, src)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().split() == ["13090301", "1", "3"]


def test_array_index_function_locals(tmp_path):
    r = run_vm(tmp_path, PROG)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().split() == ["10", "1", "0"]


def test_array_index_jit_and_aot_match(tmp_path):
    for opt in (0, 2, 3):
        r = run_vm(tmp_path, PROG, opt=opt, extra=["--jit-threshold", "1"])
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
        assert r.stdout.decode().split() == ["10", "1", "0"]
        a = run_aot(tmp_path, PROG, opt=opt)
        assert a.returncode == 0, a.stderr.decode("utf-8", "replace")
        assert a.stdout.decode().split() == ["10", "1", "0"]


def test_array_store_in_loop_jit(tmp_path):
    src = """function scale(n)
{
    let a = [1.0, 2.0, 3.0, 4.0]
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set a[i] = a[i] * 2.0
        set s = s + a[i]
        set i = i + 1
    }
    return s
}
print(scale(4))
"""
    for extra in ([], ["--jit-threshold", "1"]):
        r = run_vm(tmp_path, src, extra=extra)
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
        assert r.stdout.decode().strip() == "20"
    a = run_aot(tmp_path, src)
    assert a.returncode == 0, a.stderr.decode("utf-8", "replace")
    assert a.stdout.decode().strip() == "20"


def test_array_out_of_range_errors(tmp_path):
    src = "array a = [1, 2, 3]\nprint(a[3])\n"
    r = run_vm(tmp_path, src)
    assert r.returncode != 0
    assert "out of range" in (r.stderr + r.stdout).decode("utf-8", "replace")
    r = run_vm(tmp_path, src, extra=["--jit-threshold", "1"])
    assert r.returncode != 0
    assert "out of range" in (r.stderr + r.stdout).decode("utf-8", "replace")


def test_array_negative_index_errors(tmp_path):
    src = "array a = [1, 2, 3]\nprint(a[0 - 1])\n"
    r = run_vm(tmp_path, src)
    assert r.returncode != 0
    assert "out of range" in (r.stderr + r.stdout).decode("utf-8", "replace")


def test_array_non_array_and_non_numeric(tmp_path):
    src = "var x = 5\nprint(x[0])\n"
    r = run_vm(tmp_path, src)
    assert r.returncode != 0
    src = (
        'function f()\n'
        '{\n'
        '    let a = [1, 2]\n'
        '    set a[0] = "z"\n'
        '    return a[0]\n'
        '}\n'
        'print(f())\n'
    )
    r = run_vm(tmp_path, src)
    assert r.returncode != 0
    src = (
        'function f()\n'
        '{\n'
        '    let a = [1, 2]\n'
        '    return a[0 - 1]\n'
        '}\n'
        'print(f())\n'
    )
    r = run_vm(tmp_path, src)
    assert r.returncode != 0


def test_array_matrix_linear_index(tmp_path):
    src = """function f(n)
{
    let m = [[1.0, 2.0], [3.0, 4.0]]
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + m[i]
        set i = i + 1
    }
    return s
}
print(f(4))
"""
    r = run_vm(tmp_path, src, extra=["--jit-threshold", "1"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().strip() == "10"


def test_array_literal_index(tmp_path):
    src = "print([10, 20, 30][2])\nprint([10, 20, 30][0] + 1)\n"
    r = run_vm(tmp_path, src)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().split() == ["30", "11"]


def test_array_strict_uninitialized(tmp_path):
    src = """#%strict = on
function f()
{
    let a = [1, 2]
    set a[0] = 5
    return a[0]
}
print(f())
"""
    r = run_vm(tmp_path, src)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().strip() == "5"


def test_string_intern_semantics(tmp_path):
    src = (
        'var a = text_concat("he", "llo")\n'
        'var b = lower("HELLO")\n'
        'var c = "hello"\n'
        "print(a == c)\n"
        "print(a == b)\n"
        "print(strlen(text_concat(a, b)))\n"
        "print(a < b)\n"
    )
    out = run_vm(tmp_path, src).stdout.decode().split()
    assert out == ["1", "1", "10", "0"]


def test_stage0_stage1_parity(tmp_path):
    stage1 = tmp_path / "stage1.cbc"
    asm = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
    r = run([COSMICC, asm, "-o", stage1])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    src = make_prog(tmp_path, PROG)
    a = tmp_path / "a.cbc"
    b = tmp_path / "b.cbc"
    assert run([COSMICC, src, "-o", a]).returncode == 0
    r = run([BUILD / ("cosmicvm.exe" if sys.platform == "win32" else "cosmicvm"),
             stage1, "--", src, "-o", b])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert a.read_bytes() == b.read_bytes()
