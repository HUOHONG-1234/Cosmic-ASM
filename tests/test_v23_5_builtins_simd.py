"""v23.5: AVX2 fast paths for the double array/matrix builtins.

Covers the scalar->SIMD rewrites of dot / array_sum / matrix_add /
matrix_scale / matrix_sub / matrix_norm (Frobenius) / matrix_det /
matrix_inverse: elementwise ops (AVX2, bit-identical) run always on v2,
reductions (4 vector accumulators) and fused updates (fnmadd) need
#%reassoc / #%fma.  Both directive combinations must match the reference.
"""

from __future__ import annotations

import math
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_env_build = os.environ.get("COSMIC_NATIVE_DIR")
BUILD = Path(_env_build) if _env_build else ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")

N = 1001  # not divisible by 4 or 16 -> vector tail coverage
MR, MC = 17, 17
DN = 6

SRC = """#%math = float64
@FLAGS@function main()
{
    let n = @N@
    let a = array_fill(n, 0.0)
    let b = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {
        set a[i] = ((i * 3 + 1) % 7) * 0.5 + 1.0
        set b[i] = ((i * 5 + 2) % 13) * 0.25 + 0.5
        set i = i + 1
    }
    print(dot(a, b))
    print(array_sum(a))
    let M = matrix_identity(@MR@)
    set M[0] = 0.0
    let r = 0
    while (r < @MR@)
    {
        let c = 0
        while (c < @MC@)
        {
            set M[r * @MC@ + c] = ((r * 7 + c * 3) % 11) * 0.25 - 1.0
            set c = c + 1
        }
        set r = r + 1
    }
    print(matrix_norm(M, "fro"))
    let P = matrix_add(M, M)
    print(P[0])
    print(P[@MLAST@])
    let Q = matrix_sub(M, M)
    print(Q[3])
    let S = matrix_scale(M, 3.5)
    print(S[@MLAST@])
    let D = matrix_identity(@DN@)
    set D[0] = 0.0
    let u = 0
    while (u < @DN@)
    {
        let v = 0
        while (v < @DN@)
        {
            set D[u * @DN@ + v] = ((u * 3 + v * 5) % 7) * 0.25 - 0.75
            set v = v + 1
        }
        set u = u + 1
    }
    let w = 0
    while (w < @DN@)
    {
        set D[w * @DN@ + w] = D[w * @DN@ + w] + 10.0
        set w = w + 1
    }
    print(matrix_det(D))
    let inv = matrix_inverse(D)
    print(inv[0])
    print(inv[7])
    print(inv[@ILAST@])
}
main()
"""


def _run(flags: str, tmp_path: Path) -> list[float]:
    src = tmp_path / ("simd_" + ("fast" if flags else "strict") + ".cos")
    src.write_text(SRC.replace("@FLAGS@", flags).replace("@N@", str(N))
                   .replace("@MR@", str(MR)).replace("@MC@", str(MC))
                   .replace("@MLAST@", str(MR * MC - 1)).replace("@DN@", str(DN))
                   .replace("@ILAST@", str(DN * DN - 1)), encoding="utf-8")
    r = subprocess.run([str(COSMIC), "run", str(src), "--no-cache", "--no-jit", "-O2"],
                       capture_output=True, cwd=ROOT)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return [float(x) for x in r.stdout.decode().strip().splitlines()]


def _reference():
    a = [((i * 3 + 1) % 7) * 0.5 + 1.0 for i in range(N)]
    b = [((i * 5 + 2) % 13) * 0.25 + 0.5 for i in range(N)]
    dot = sum(x * y for x, y in zip(a, b))
    asum = sum(a)
    m = [((r * 7 + c * 3) % 11) * 0.25 - 1.0 for r in range(MR) for c in range(MC)]
    fro = math.sqrt(sum(x * x for x in m))
    assert MR == MC  # square matrix built with matrix_identity(MR)
    d = [[((u * 3 + v * 5) % 7) * 0.25 - 0.75 + (10.0 if u == v else 0.0)
          for v in range(DN)] for u in range(DN)]
    # Gaussian elimination determinant and Gauss-Jordan inverse in Python.
    a2 = [row[:] for row in d]
    det = 1.0
    for col in range(DN):
        piv = max(range(col, DN), key=lambda rr: abs(a2[rr][col]))
        if piv != col:
            a2[col], a2[piv] = a2[piv], a2[col]
            det = -det
        pv = a2[col][col]
        det *= pv
        for rr in range(col + 1, DN):
            f = a2[rr][col] / pv
            for j in range(col + 1, DN):
                a2[rr][j] -= f * a2[col][j]
    aug = [d[i][:] + [1.0 if i == j else 0.0 for j in range(DN)] for i in range(DN)]
    for col in range(DN):
        piv = max(range(col, DN), key=lambda rr: abs(aug[rr][col]))
        aug[col], aug[piv] = aug[piv], aug[col]
        pv = aug[col][col]
        aug[col] = [x / pv for x in aug[col]]
        for rr in range(DN):
            if rr != col:
                f = aug[rr][col]
                aug[rr] = [x - f * y for x, y in zip(aug[rr], aug[col])]
    inv = [aug[i][DN:] for i in range(DN)]
    return (dot, asum, fro, 2.0 * m[0], 2.0 * m[-1], 0.0, 3.5 * m[-1], det,
            inv[0][0], inv[1][1], inv[DN - 1][DN - 1])


def test_v235_builtins_simd_strict_and_reassoc_fma(tmp_path):
    ref = _reference()
    names = ["dot", "array_sum", "norm_fro", "add0", "add_last", "sub3", "scale_last",
             "det", "inv0", "inv7", "inv_last"]
    outs = {"strict": _run("", tmp_path), "reassoc+fma": _run("#%reassoc = on\n#%fma = on\n", tmp_path)}
    for mode, got in outs.items():
        assert len(got) == len(ref), (mode, got)
        for name, g, w in zip(names, got, ref):
            assert abs(g - w) <= 1e-9 * max(1.0, abs(w)), (mode, name, g, w)


NT_SRC = """#%math = float64
@FLAGS@function main()
{
    let n = 513
    let len = n * n
    let a = matrix_identity(n)
    let i = 0
    while (i < len)
    {
        set a[i] = ((i * 7 + 3) % 23) * 0.125 - 1.0
        set i = i + 1
    }
    let half = 131584
    let b = matrix_scale(a, 2.0)
    let s = matrix_add(a, b)
    let d = matrix_sub(b, a)
    print(s[0])
    print(s[len - 1])
    print(s[half])
    print(d[0])
    print(d[len - 1])
    print(b[half])
}
main()
"""


def test_v237_builtins_nt_store_path(tmp_path):
    """v23.7: >= 2 MB results take the non-temporal store path of
    matrix_add/sub/scale.  The destination is only 16-byte aligned (GC data),
    so the head/tail up to the 64-byte line boundary use normal stores; the
    values must still be bit-identical to the scalar order."""
    src = NT_SRC.replace("@FLAGS@", "")
    path = tmp_path / "simd_nt.cos"
    path.write_text(src, encoding="utf-8")
    r = subprocess.run([str(COSMIC), "run", str(path), "--no-cache", "--no-jit", "-O2"],
                       capture_output=True, cwd=ROOT)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    got = [float(x) for x in r.stdout.decode().split()]
    n = 513
    length = n * n
    assert length >= 262144
    a = [((i * 7 + 3) % 23) * 0.125 - 1.0 for i in range(length)]
    expect = [3.0 * a[0], 3.0 * a[length - 1], 3.0 * a[length // 2],
              a[0], a[length - 1], 2.0 * a[length // 2]]
    assert got == expect, (got, expect)
