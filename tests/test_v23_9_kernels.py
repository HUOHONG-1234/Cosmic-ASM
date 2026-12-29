"""v23.9 tests: four-column blocked Gaussian elimination.

matrix_det / matrix_inverse now factor a panel of four columns first and
update the trailing rectangle with the four rank-1 terms at once (four target
rows per pass).  Per element the terms are still applied in ascending k with
one rounded operation each, so the result must stay bit-identical to the
column-at-a-time code (COSMIC_NO_ELIMBLOCK=1) and to any thread count.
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


def _src(n: int, shift: float = 20.0) -> str:
    return f"""#%math = float64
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
            set m[i * n + j] = ((i * 37 + j * 17) % 1009 - 504) * 0.001
            set j = j + 1
        }}
        set m[i * n + i] = m[i * n + i] + {shift}
        set i = i + 1
    }}
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    let k = 0
    let s = 0.0
    while (k < n * n)
    {{
        set s = s + inv[k] * (k + 1.0)
        set k = k + 1
    }}
    print(s)
    print(matrix_norm(matrix_mul(m, inv), "fro"))
}}
main()
"""


def _run(src: str, tmp_path: Path, name: str, env_extra: dict[str, str]):
    path = tmp_path / f"{name}.cos"
    path.write_text(src, encoding="utf-8")
    env = dict(os.environ)
    for k in ("COSMIC_THREADS", "COSMIC_NO_ELIMBLOCK"):
        env.pop(k, None)
    env.update(env_extra)
    return subprocess.run([str(COSMIC), "run", path, "--no-cache", "--no-jit"],
                          capture_output=True, cwd=ROOT, env=env)


def test_v239_lapack_blocked_matches_columnwise(tmp_path: Path) -> None:
    # Sizes with and without a full panel tail (n % 4) and across the size
    # where the elimination starts using the thread pool.
    for n in (8, 13, 21, 64, 100):
        src = _src(n)
        blocked = _run(src, tmp_path, f"b{n}", {})
        plain = _run(src, tmp_path, f"p{n}", {"COSMIC_NO_ELIMBLOCK": "1"})
        assert blocked.returncode == 0, blocked.stderr.decode("utf-8", "replace")
        assert plain.returncode == 0, plain.stderr.decode("utf-8", "replace")
        assert blocked.stdout == plain.stdout, (n, blocked.stdout, plain.stdout)


def test_v239_lapack_thread_count_bit_identical(tmp_path: Path) -> None:
    src = _src(160)
    one = _run(src, tmp_path, "t1", {"COSMIC_THREADS": "1"})
    auto = _run(src, tmp_path, "ta", {})
    six = _run(src, tmp_path, "t6", {"COSMIC_THREADS": "6"})
    assert one.returncode == 0, one.stderr.decode("utf-8", "replace")
    assert auto.returncode == 0, auto.stderr.decode("utf-8", "replace")
    assert one.stdout == auto.stdout == six.stdout
    out = one.stdout.decode().split()
    # ||A * A^-1||_F is sqrt(n) when A * A^-1 is the identity
    assert abs(float(out[2]) - 160 ** 0.5) < 1e-7, out


def test_v239_lapack_matches_python_reference(tmp_path: Path) -> None:
    n = 24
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
            set m[i * n + j] = ((i * 5 + j * 7) % 23 - 11) * 0.05
            set j = j + 1
        }}
        set m[i * n + i] = m[i * n + i] + 4.0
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
    r = _run(src, tmp_path, "ref", {})
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    got = [float(x) for x in r.stdout.decode().split()]
    a = [[(((i * 5 + j * 7) % 23 - 11) * 0.05) + (4.0 if i == j else 0.0) for j in range(n)]
         for i in range(n)]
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
            assert abs(inv[i * n + j] - aug[i][n + j]) <= 1e-11 * max(1.0, abs(aug[i][n + j]))


def test_v239_lapack_singular_through_blocked(tmp_path: Path) -> None:
    # Row 1 == 2 * row 0: the zero pivot shows up inside the first blocked panel.
    singular = """#%math = float64
function main()
{
    let m = matrix_identity(6)
    set m[0] = 1.0
    set m[6] = 2.0
    set m[7] = 0.0
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    print(inv[0])
}
main()
"""
    r = _run(singular, tmp_path, "singular", {})
    assert r.returncode != 0
    assert "invertible" in r.stderr.decode("utf-8", "replace"), r.stderr
    assert r.stdout.decode().strip() == "0"

    # Dependency between the last two rows: the zero pivot appears in the last
    # full panel / tail of a size that is not a multiple of four.
    last = """#%math = float64
function main()
{
    let n = 9
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {
        let j = 0
        while (j < n)
        {
            set m[i * n + j] = ((i * 7 + j * 5) % 11 - 5) * 0.25
            set j = j + 1
        }
        set m[i * n + i] = m[i * n + i] + 3.0
        set i = i + 1
    }
    let j2 = 0
    while (j2 < n)
    {
        set m[(n - 1) * n + j2] = m[(n - 2) * n + j2]
        set j2 = j2 + 1
    }
    print(matrix_det(m))
    let inv = matrix_inverse(m)
    print(inv[0])
}
main()
"""
    r = _run(last, tmp_path, "singular_tail", {})
    assert r.returncode != 0
    assert r.stdout.decode().strip() == "0"
