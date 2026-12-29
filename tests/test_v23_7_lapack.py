"""v23.7 tests: matrix_det / matrix_inverse row-parallel elimination.

The elimination stays sequential over columns but the row updates of a column
are split over the thread pool; every element does the same IEEE operations in
the same order, so the result must be bit-identical for any thread count.
Also covers the trimmed Gauss-Jordan update (columns left of the pivot are
already the identity), the singular / depth-0 error paths and sizes big enough
to actually enter the threaded path (n >= 96).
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


def _src(n: int, extra: str = "") -> str:
    return f"""#%math = float64
{extra}function main()
{{
    let n = {n}
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {{
        let j = 0
        while (j < n)
        {{
            set m[i * n + j] = ((i * 7 + j * 3) % 11) * 0.25 - 1.0
            set j = j + 1
        }}
        set m[i * n + i] = m[i * n + i] + 20.0
        set i = i + 1
    }}
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    print(inv[0])
    print(inv[n * n - 1])
    print(matrix_norm(matrix_mul(m, inv), "fro"))
}}
main()
"""


def _run(src: str, tmp_path: Path, name: str, threads: str | None):
    path = tmp_path / f"{name}.cos"
    path.write_text(src, encoding="utf-8")
    env = dict(os.environ)
    env.pop("COSMIC_THREADS", None)
    if threads is not None:
        env["COSMIC_THREADS"] = threads
    return subprocess.run([str(COSMIC), "run", path, "--no-cache", "--no-jit", "--no-cache"],
                          capture_output=True, cwd=ROOT, env=env)


def test_v237_lapack_thread_count_bit_identical(tmp_path: Path) -> None:
    # n=160: the elimination uses up to 5 worker threads (n/32), so 1t vs auto
    # really exercises the row-parallel path.
    src = _src(160)
    one = _run(src, tmp_path, "lapack_1t", "1")
    auto = _run(src, tmp_path, "lapack_auto", None)
    assert one.returncode == 0, one.stderr.decode("utf-8", "replace")
    assert auto.returncode == 0, auto.stderr.decode("utf-8", "replace")
    assert one.stdout == auto.stdout, (one.stdout, auto.stdout)
    out = one.stdout.decode().split()
    assert len(out) == 4, out
    # ||A * A^-1||_F is sqrt(n) when A * A^-1 is the identity
    assert abs(float(out[3]) - 160 ** 0.5) < 1e-8


def test_v237_lapack_matches_python_reference(tmp_path: Path) -> None:
    n = 12
    src = f"""#%math = float64
function main()
{{
    let n = {n}
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {{
        let j = 0
        while (j < n)
        {{
            set m[i * n + j] = ((i * 5 + j * 3) % 7) * 0.25 - 0.75
            set j = j + 1
        }}
        set m[i * n + i] = m[i * n + i] + 10.0
        set i = i + 1
    }}
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    let k = 0
    while (k < n * n)
    {{
        print(inv[k])
        set k = k + 1
    }}
}}
main()
"""
    r = _run(src, tmp_path, "lapack_ref", "1")
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    got = [float(x) for x in r.stdout.decode().split()]
    a = [[(((i * 5 + j * 3) % 7) * 0.25 - 0.75) + (10.0 if i == j else 0.0) for j in range(n)]
         for i in range(n)]
    # same algorithm as the builtin: Gaussian elimination determinant and
    # Gauss-Jordan inverse with partial pivoting
    work = [row[:] for row in a]
    det = 1.0
    for col in range(n):
        piv = max(range(col, n), key=lambda rr: abs(work[rr][col]))
        if piv != col:
            work[col], work[piv] = work[piv], work[col]
            det = -det
        pv = work[col][col]
        det *= pv
        for rr in range(col + 1, n):
            f = work[rr][col] / pv
            for j in range(col + 1, n):
                work[rr][j] -= f * work[col][j]
    aug = [a[i][:] + [1.0 if i == j else 0.0 for j in range(n)] for i in range(n)]
    for col in range(n):
        piv = max(range(col, n), key=lambda rr: abs(aug[rr][col]))
        if piv != col:
            aug[col], aug[piv] = aug[piv], aug[col]
        d = aug[col][col]
        aug[col] = [x / d for x in aug[col]]
        for rr in range(n):
            if rr == col:
                continue
            f = aug[rr][col]
            for j in range(col + 1, 2 * n):
                aug[rr][j] -= f * aug[col][j]
            aug[rr][col] = 0.0
    assert abs(got[0] - det) <= 1e-9 * max(1.0, abs(det))
    inv = got[1:]
    for i in range(n):
        for j in range(n):
            assert abs(inv[i * n + j] - aug[i][n + j]) <= 1e-12 * max(1.0, abs(aug[i][n + j]))


def test_v237_lapack_singular_and_small(tmp_path: Path) -> None:
    singular = """#%math = float64
function main()
{
    let m = matrix_identity(3)
    set m[0] = 1.0
    set m[1] = 2.0
    set m[3] = 2.0
    set m[4] = 4.0
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    print(inv[0])
    return 0
}
main()
"""
    r = _run(singular, tmp_path, "lapack_singular", "1")
    assert r.returncode != 0
    assert "invertible" in r.stderr.decode("utf-8", "replace"), r.stderr
    assert r.stdout.decode().strip() == "0"

    small = """#%math = float64
function main()
{
    let a = matrix_identity(1)
    set a[0] = 4.0
    print(matrix_det(a))
    print(matrix_inverse(a)[0])
    let b = matrix_identity(2)
    set b[0] = 2.0
    set b[1] = 0.0
    set b[2] = 0.0
    set b[3] = 0.25
    print(matrix_det(b))
    print(matrix_inverse(b)[0])
    print(matrix_inverse(b)[3])
}
main()
"""
    r = _run(small, tmp_path, "lapack_small", "1")
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert r.stdout.decode().split() == ["4", "0.25", "0.5", "0.5", "4"]
