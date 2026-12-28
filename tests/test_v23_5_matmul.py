"""v23.5 tests: strip-mode threaded FMA GEMM, odd kc/shape paths, aligned GEMV."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_env_build = os.environ.get("COSMIC_NATIVE_DIR")
BUILD = Path(_env_build) if _env_build else ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def run_cosmic(args: list[str], threads: str | None, extra_env: dict | None = None):
    env = dict(os.environ)
    if threads is not None:
        env["COSMIC_THREADS"] = threads
    if extra_env:
        env.update(extra_env)
    return subprocess.run([str(COSMIC)] + args, capture_output=True, cwd=ROOT, env=env)


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def _mat_lit(rows: int, cols: int, seed: int) -> str:
    out = []
    for i in range(rows):
        cells = []
        for j in range(cols):
            if seed == 0:
                v = ((i * 7 + j * 3) % 11) * 0.25 - 1.0
            else:
                v = ((i * 5 + j * 2) % 13) * 0.125 - 0.5
            cells.append(repr(v))
        out.append("[" + ", ".join(cells) + "]")
    return "[" + ", ".join(out) + "]"


def _vec_lit(n: int) -> str:
    return "[" + ", ".join(repr(1.25 - (j % 17) * 0.125) for j in range(n)) + "]"


def _mm_ref(rows: int, inner: int, cols: int, r: int, c: int) -> float:
    s = 0.0
    for k in range(inner):
        av = ((r * 7 + k * 3) % 11) * 0.25 - 1.0
        bv = ((k * 5 + c * 2) % 13) * 0.125 - 0.5
        s += av * bv
    return s


def _mv_ref(rows: int, cols: int, r: int) -> float:
    s = 0.0
    for k in range(cols):
        av = ((r * 7 + k * 3) % 11) * 0.25 - 1.0
        xv = 1.25 - (k % 17) * 0.125
        s += av * xv
    return s


MM_SRC = """#%math = float64
#%fma = on
array A = {a}
array B = {b}
array C = matrix_mul(A, B)
print(matrix_rows(C))
print(matrix_cols(C))
print(matrix_at(C, 0, 0))
print(matrix_at(C, 2, 4))
print(matrix_at(C, {last_r}, {last_c}))
print(matrix_at(C, 1, {last_c}))
"""

MV_SRC = """#%math = float64
#%fma = on
function ysum(y, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + y[i]
        set i = i + 1
    }}
    return s
}}
array M = {m}
array x = {x}
array y = matrix_vec_mul(M, x)
print(y[0])
print(y[{mid}])
print(y[{last}])
print(ysum(y, {rows}))
"""


def _check_mm(tmp_path: Path, rows: int, inner: int, cols: int) -> None:
    src = tmp_path / f"mm_{rows}_{inner}_{cols}.cos"
    src.write_text(MM_SRC.format(a=_mat_lit(rows, inner, 0), b=_mat_lit(inner, cols, 1),
                                 last_r=rows - 1, last_c=cols - 1), encoding="utf-8")
    outs = []
    for threads in ("1", "3", "6"):
        r = run_cosmic(["run", str(src), "--no-cache", "--no-jit", "-O2"], threads)
        assert r.returncode == 0, err_text(r)
        outs.append(out_text(r).strip().splitlines())
    base = outs[0]
    for o in outs[1:]:
        assert o == base, (rows, inner, cols, o, base)
    assert base[0] == str(rows) and base[1] == str(cols)
    for got, (r, c) in zip([float(x) for x in base[2:]],
                           [(0, 0), (2, 4), (rows - 1, cols - 1), (1, cols - 1)]):
        want = _mm_ref(rows, inner, cols, r, c)
        assert abs(got - want) <= 1e-9 * max(1.0, abs(want)), (rows, inner, cols, r, c, got, want)


def test_v235_fma_gemm_odd_shapes_bitwise_across_threads(tmp_path):
    """Strip tasks, <12 column tails, <4 row tails and non-multiple-of-4 kc."""
    for shape in ((13, 53, 29), (17, 33, 10), (9, 100, 25)):
        _check_mm(tmp_path, *shape)


def test_v235_fma_gemm_multiple_kc_blocks_odd_remainder(tmp_path):
    """inner=301 crosses one 256-wide k block plus a 45-wide block (kc%4==1)."""
    _check_mm(tmp_path, 5, 301, 17)


def _check_mv(tmp_path: Path, rows: int, cols: int) -> None:
    src = tmp_path / f"mv_{rows}_{cols}.cos"
    src.write_text(MV_SRC.format(m=_mat_lit(rows, cols, 0), x=_vec_lit(cols),
                                 rows=rows, mid=rows // 2, last=rows - 1), encoding="utf-8")
    outs = []
    for threads in ("1", "4"):
        r = run_cosmic(["run", str(src), "--no-cache", "--no-jit", "-O2"], threads)
        assert r.returncode == 0, err_text(r)
        outs.append(out_text(r).strip().splitlines())
    base = outs[0]
    assert outs[1] == base, (rows, cols, outs)
    got = [float(x) for x in base]
    for g, row in zip(got[:3], (0, rows // 2, rows - 1)):
        want = _mv_ref(rows, cols, row)
        assert abs(g - want) <= 1e-9 * max(1.0, abs(want)), (rows, cols, row, g, want)
    total = sum(_mv_ref(rows, cols, i) for i in range(rows))
    assert abs(got[3] - total) <= 1e-8 * max(1.0, abs(total)), (rows, cols, got[3], total)


def test_v235_fma_gemv_odd_cols_and_aligned_paths(tmp_path):
    """cols%4!=0 falls back; cols%4==0 takes the aligned peel + x copy path."""
    for rows, cols in ((37, 53), (37, 300)):
        _check_mv(tmp_path, rows, cols)


def test_v235_threaded_gemm_still_bitwise_with_pool_env_hooks(tmp_path):
    """COSMIC_MM_SPIN=0 (pure CV wait) and COSMIC_MM_DEBUG=1 still work with strips."""
    n = 160
    src = tmp_path / "mm160.cos"
    lines = ["#%math = float64", "#%fma = on"]
    a = _mat_lit(n, n, 0)
    b = _mat_lit(n, n, 1)
    lines.append(f"array A = {a}")
    lines.append(f"array B = {b}")
    lines.append("array C = matrix_mul(A, B)")
    lines.append("print(matrix_at(C, 0, 0))")
    lines.append("print(matrix_at(C, 159, 159))")
    src.write_text("\n".join(lines) + "\n", encoding="utf-8")
    r = run_cosmic(["run", str(src), "--no-cache", "--no-jit", "-O2"], None,
                   {"COSMIC_MM_SPIN": "0", "COSMIC_MM_CALIBRATE": "0", "COSMIC_MM_DEBUG": "1"})
    assert r.returncode == 0, err_text(r)
    assert "mm: auto threads=" in err_text(r)
    vals = [float(x) for x in out_text(r).strip().splitlines()]
    for got, (rr, cc) in zip(vals, ((0, 0), (n - 1, n - 1))):
        want = _mm_ref(n, n, n, rr, cc)
        assert abs(got - want) <= 1e-9 * max(1.0, abs(want)), (rr, cc, got, want)
