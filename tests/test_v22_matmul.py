"""v22 tests: matrix_mul fast kernel parity and opt-in FMA behavior."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT)


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


N = 24


def expected_entry(i: int, j: int) -> float:
    s = 0.0
    for k in range(N):
        av = ((i * 7 + k * 3) % 11) * 0.25 - 1.0
        bv = ((k * 5 + j * 2) % 13) * 0.125 - 0.5
        s += av * bv
    return s


ABS_MAT_SRC = """#%math = float64
{extra}function fill(seed, n)
{{
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {{
        let j = 0
        while (j < n)
        {{
            if (seed == 0)
            {{
                set m[i * n + j] = ((i * 7 + j * 3) % 11) * 0.25 - 1.0
            }}
            else
            {{
                set m[i * n + j] = ((i * 5 + j * 2) % 13) * 0.125 - 0.5
            }}
            set j = j + 1
        }}
        set i = i + 1
    }}
    return m
}}
array A = fill(0, {n})
array B = fill(1, {n})
array C = matrix_mul(A, B)
print(matrix_at(C, 0, 0))
print(matrix_at(C, 7, 19))
print(matrix_at(C, 23, 23))
"""


def test_matrix_mul_fast_kernel(tmp_path):
    src = tmp_path / "mm.cos"
    src.write_text(ABS_MAT_SRC.format(extra="", n=N), encoding="utf-8")
    r_i = run([COSMIC, "run", src, "--no-cache", "--no-jit", "-O2"])
    r_j = run([COSMIC, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert r_i.returncode == 0, err_text(r_i)
    assert r_j.returncode == 0, err_text(r_j)
    assert out_text(r_i) == out_text(r_j)
    vals = [float(x) for x in out_text(r_i).strip().splitlines()]
    assert len(vals) == 3
    for got, (i, j) in zip(vals, [(0, 0), (7, 19), (23, 23)]):
        want = expected_entry(i, j)
        assert abs(got - want) <= 1e-8 * max(1.0, abs(want)), (got, want)
    if sys.platform == "win32":
        exe = tmp_path / "mm.exe"
        rb = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
        assert rb.returncode == 0, err_text(rb)
        ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
        assert ra.returncode == 0, err_text(ra)
        assert out_text(ra) == out_text(r_i)


def test_matrix_mul_fma_optin(tmp_path):
    src = tmp_path / "mm_fma.cos"
    src.write_text(ABS_MAT_SRC.format(extra="#%fma = on\n#%reassoc = on\n", n=N), encoding="utf-8")
    r_i = run([COSMIC, "run", src, "--no-cache", "--no-jit", "-O2"])
    r_j = run([COSMIC, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert r_i.returncode == 0, err_text(r_i)
    assert r_j.returncode == 0, err_text(r_j)
    vi = [float(x) for x in out_text(r_i).strip().splitlines()]
    vj = [float(x) for x in out_text(r_j).strip().splitlines()]
    for a, b in zip(vi, vj):
        assert abs(a - b) <= 1e-9 * max(1.0, abs(a)), (a, b)
