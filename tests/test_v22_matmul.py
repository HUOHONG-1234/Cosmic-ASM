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


THREADED_SRC = """#%math = float64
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
print(matrix_at(C, {n} - 1, {n} - 1))
print(matrix_at(C, 33, 5))
"""


def _mm_output(tmp_path, name, src_text, env=None):
    src = tmp_path / name
    src.write_text(src_text, encoding="utf-8")
    import os as _os
    e = dict(_os.environ)
    if env:
        e.update(env)
    r = subprocess.run([str(COSMIC), "run", "--no-cache", str(src)], capture_output=True, cwd=ROOT, env=e)
    assert r.returncode == 0, err_text(r)
    return out_text(r)


def test_matrix_mul_threads_bitwise_identical(tmp_path):
    """#%threads / COSMIC_THREADS must not change a single bit of the result."""
    n = 96
    base = _mm_output(tmp_path, "mm_t1.cos", THREADED_SRC.format(extra="", n=n),
                      env={"COSMIC_THREADS": "1"})
    for t in ("2", "4", "6"):
        got = _mm_output(tmp_path, f"mm_t{t}.cos", THREADED_SRC.format(extra="", n=n),
                         env={"COSMIC_THREADS": t})
        assert got == base, (t, got, base)
    with_dir = _mm_output(tmp_path, "mm_dir.cos",
                          THREADED_SRC.format(extra="#%threads = 4\n", n=n),
                          env={"COSMIC_THREADS": "1"})
    assert with_dir == base


def test_threads_directive_parsing(tmp_path):
    src = tmp_path / "thr.cos"
    src.write_text("#%threads = 4\nprint(1)\n", encoding="utf-8")
    r = run([COSMIC, "dump", src])
    assert r.returncode == 0, err_text(r)
    assert "threads=4" in out_text(r).splitlines()[0]
    bad = tmp_path / "thr_bad.cos"
    bad.write_text("#%threads = 999\nprint(1)\n", encoding="utf-8")
    rb = run([COSMIC, "check", bad])
    assert rb.returncode != 0
    assert "threads" in err_text(rb)


GEMV_SRC = """#%math = float64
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
function fillx(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = 1.25 - (i % 17) * 0.125
        set i = i + 1
    }}
    return a
}}
function refmv(m, x, n)
{{
    let y = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        let s = 0.0
        let k = 0
        while (k < n)
        {{
            set s = s + m[i * n + k] * x[k]
            set k = k + 1
        }}
        set y[i] = s
        set i = i + 1
    }}
    return y
}}
function sum(a, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + a[i]
        set i = i + 1
    }}
    return s
}}
array M = fill(0, {n})
array x = fillx({n})
array y = matrix_vec_mul(M, x)
array r = refmv(M, x, {n})
print(sum(y, {n}))
print(y[0])
print(y[{mid}])
print(y[{last}])
print(sum(r, {n}))
print(r[0])
print(r[{mid}])
print(r[{last}])
"""


def _gemv_src(n: int, extra: str = "") -> str:
    return GEMV_SRC.format(extra=extra, n=n, mid=n // 2, last=n - 1)


def test_matrix_vec_mul_parity(tmp_path):
    import os

    for n in (1, 9, 24, 512):
        src = tmp_path / f"gemv_{n}.cos"
        src.write_text(_gemv_src(n), encoding="utf-8")
        outs = []
        for threads in ("1", "4"):
            env = dict(os.environ)
            env["COSMIC_THREADS"] = threads
            r = subprocess.run([str(COSMIC), "run", str(src), "--no-cache", "--no-jit", "-O2"],
                               capture_output=True, cwd=ROOT, env=env)
            assert r.returncode == 0, err_text(r)
            outs.append(out_text(r).strip().splitlines())
        assert outs[0] == outs[1], (n, outs)
        vals = [float(v) for v in outs[0]]
        assert len(vals) == 8
        for a, b in zip(vals[:4], vals[4:]):
            assert abs(a - b) <= 1e-9 * max(1.0, abs(b)), (n, a, b)

    # value check against a direct python computation for n = 9
    def mentry(i, j):
        return ((i * 7 + j * 3) % 11) * 0.25 - 1.0

    def xentry(i):
        return 1.25 - (i % 17) * 0.125

    src = tmp_path / "gemv_9b.cos"
    src.write_text(_gemv_src(9), encoding="utf-8")
    r = run([COSMIC, "run", src, "--no-cache", "--no-jit", "-O2"])
    assert r.returncode == 0, err_text(r)
    vals = [float(v) for v in out_text(r).strip().splitlines()]
    for idx, row in ((1, 0), (2, 4), (3, 8)):
        want = sum(mentry(row, k) * xentry(k) for k in range(9))
        assert abs(vals[idx] - want) <= 1e-9, (row, vals[idx], want)

    # full backend parity for the small non-square-free case
    src = tmp_path / "gemv_backends.cos"
    src.write_text(_gemv_src(24), encoding="utf-8")
    r_i = run([COSMIC, "run", src, "--no-cache", "--no-jit", "-O2"])
    r_j = run([COSMIC, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert r_i.returncode == 0 and r_j.returncode == 0, (err_text(r_i), err_text(r_j))
    assert out_text(r_i) == out_text(r_j)
    if sys.platform == "win32":
        exe = tmp_path / "gemv.exe"
        rb = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
        assert rb.returncode == 0, err_text(rb)
        ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
        assert ra.returncode == 0, err_text(ra)
        assert out_text(ra) == out_text(r_i)

ODD_SHAPE_SRC = """#%math = float64
{extra}array A = {a_lit}
array B = {b_lit}
array C = matrix_mul(A, B)
print(matrix_rows(C))
print(matrix_cols(C))
print(matrix_at(C, 0, 0))
print(matrix_at(C, 3, 7))
print(matrix_at(C, {last_r}, {last_c}))
print(matrix_at(C, 2, 4))
"""


def _lit(rows: int, cols: int, seed: int) -> str:
    rows_txt = []
    for i in range(rows):
        cells = []
        for j in range(cols):
            if seed == 0:
                v = ((i * 7 + j * 3) % 11) * 0.25 - 1.0
            else:
                v = ((i * 5 + j * 2) % 13) * 0.125 - 0.5
            cells.append(repr(v))
        rows_txt.append("[" + ", ".join(cells) + "]")
    return "[" + ", ".join(rows_txt) + "]"


def _odd_reference(rows: int, inner: int, cols: int, r: int, c: int) -> float:
    s = 0.0
    for k in range(inner):
        av = ((r * 7 + k * 3) % 11) * 0.25 - 1.0
        bv = ((k * 5 + c * 2) % 13) * 0.125 - 0.5
        s += av * bv
    return s


def test_matrix_mul_odd_shapes_parity(tmp_path):
    """v22.4: rectangular and non-multiple-of-4/8 shapes (microkernel tails)."""
    import os

    rows, inner, cols = 17, 13, 23
    for extra in ("", "#%fma = on\n"):
        src = tmp_path / ("odd_fma.cos" if extra else "odd.cos")
        src.write_text(ODD_SHAPE_SRC.format(
            extra=extra, a_lit=_lit(rows, inner, 0), b_lit=_lit(inner, cols, 1),
            last_r=rows - 1, last_c=cols - 1), encoding="utf-8")
        outs = []
        for threads in ("1", "4"):
            env = dict(os.environ)
            env["COSMIC_THREADS"] = threads
            for cmd in ([str(COSMIC), "run", str(src), "--no-cache", "--no-jit", "-O2"],
                        [str(COSMIC), "run", str(src), "--no-cache", "--jit-threshold", "1", "-O2"]):
                r = subprocess.run(cmd, capture_output=True, cwd=ROOT, env=env)
                assert r.returncode == 0, err_text(r)
                outs.append(out_text(r).strip().splitlines())
        if sys.platform == "win32":
            exe = tmp_path / ("odd_fma.exe" if extra else "odd.exe")
            rb = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
            assert rb.returncode == 0, err_text(rb)
            ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
            assert ra.returncode == 0, err_text(ra)
            outs.append(out_text(ra).strip().splitlines())
        base = outs[0]
        assert base[0] == str(rows) and base[1] == str(cols)
        if not extra:
            for o in outs[1:]:
                assert o == base, (o, base)
        else:
            for o in outs[1:]:
                for x, y in zip(base[2:], o[2:]):
                    a, b = float(x), float(y)
                    assert abs(a - b) <= 1e-9 * max(1.0, abs(a)), (a, b)
        for got, (r, c) in zip([float(x) for x in base[2:]],
                               [(0, 0), (3, 7), (rows - 1, cols - 1), (2, 4)]):
            want = _odd_reference(rows, inner, cols, r, c)
            assert abs(got - want) <= 1e-9 * max(1.0, abs(want)), (r, c, got, want)

def test_matrix_mul_threads_bitwise_large(tmp_path):
    """v22.5: n=256 (work 16.7M, well above the 4e6 threading threshold) really
    runs the worker pool; every thread count must stay bit-identical."""
    n = 256
    for extra, tag in (("", "strict"), ("#%fma = on\n", "fma")):
        base = _mm_output(tmp_path, f"mm_lg_{tag}_t1.cos", THREADED_SRC.format(extra=extra, n=n),
                          env={"COSMIC_THREADS": "1"})
        for t in ("2", "3", "4", "6"):
            got = _mm_output(tmp_path, f"mm_lg_{tag}_t{t}.cos", THREADED_SRC.format(extra=extra, n=n),
                             env={"COSMIC_THREADS": t})
            assert got == base, (tag, t, got, base)


LARGE_REF_SRC = """#%math = float64
function fill(seed, n)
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
{prints}
"""


def _large_expected(i: int, j: int, n: int) -> float:
    s = 0.0
    for k in range(n):
        av = ((i * 7 + k * 3) % 11) * 0.25 - 1.0
        bv = ((k * 5 + j * 2) % 13) * 0.125 - 0.5
        s += av * bv
    return s


def test_matrix_mul_large_reference(tmp_path):
    """v22.5: 512x512 (multiple NC/KC/MC blocks, threaded) against a direct
    Python reference; entries span block boundaries and both matrix edges."""
    import os

    n = 512
    points = [(0, 0), (0, n - 1), (3, 7), (127, 300), (255, 255), (300, 500),
              (n - 1, 1), (n - 1, n - 1)]
    prints = "\n".join(f"print(matrix_at(C, {i}, {j}))" for i, j in points)
    src = tmp_path / "mm_512.cos"
    src.write_text(LARGE_REF_SRC.format(n=n, prints=prints), encoding="utf-8")
    outs = []
    for threads in ("1", "4"):
        env = dict(os.environ)
        env["COSMIC_THREADS"] = threads
        env["COSMIC_MM_CALIBRATE"] = "0"
        r = subprocess.run([str(COSMIC), "run", str(src), "--no-cache", "--jit-threshold", "1", "-O2"],
                           capture_output=True, cwd=ROOT, env=env)
        assert r.returncode == 0, err_text(r)
        outs.append(out_text(r))
    assert outs[0] == outs[1]
    vals = [float(v) for v in outs[0].strip().splitlines()]
    assert len(vals) == len(points)
    for got, (i, j) in zip(vals, points):
        want = _large_expected(i, j, n)
        assert abs(got - want) <= 1e-9 * max(1.0, abs(want)), (i, j, got, want)


def test_matrix_mul_pool_env_hooks(tmp_path):
    """v22.5: COSMIC_MM_SPIN=0 (pure CV wait), COSMIC_MM_CALIBRATE=0 (auto =
    host cores) and the calibration debug line all keep the same result."""
    import os

    n = 256
    src_text = THREADED_SRC.format(extra="", n=n)
    base = _mm_output(tmp_path, "mm_hook_base.cos", src_text)
    got = _mm_output(tmp_path, "mm_hook_cv.cos", src_text,
                     env={"COSMIC_MM_SPIN": "0", "COSMIC_MM_CALIBRATE": "0",
                          "COSMIC_THREADS": "4"})
    assert got == base
    src = tmp_path / "mm_hook_dbg.cos"
    src.write_text(src_text, encoding="utf-8")
    env = dict(os.environ)
    env.pop("COSMIC_THREADS", None)
    env["COSMIC_MM_DEBUG"] = "1"
    r = subprocess.run([str(COSMIC), "run", "--no-cache", str(src)], capture_output=True, cwd=ROOT, env=env)
    assert r.returncode == 0, err_text(r)
    assert "mm: auto threads=" in err_text(r)


FMA_BIG_SRC = """#%math = float64
#%fma = on
function fill(seed, n)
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
function bench(n)
{{
    let A = fill(0, n)
    let B = fill(1, n)
    let C = matrix_mul(A, B)
    print(matrix_at(C, 0, 0))
    print(matrix_at(C, 0, n - 1))
    print(matrix_at(C, 3, n - 5))
    print(matrix_at(C, n - 4, n - 1))
    print(matrix_at(C, n - 1, 0))
    print(matrix_at(C, n - 7, 251 % n))
}}
bench({n})
"""


def test_matrix_mul_fma_multi_kblock(tmp_path):
    """v23: #%fma with n > MM_KC (512) crosses k blocks: the first block
    overwrites the uninitialised result from zero accumulators, later blocks
    accumulate into it.  Single-thread (full-width packed B) and threaded
    (shared packed B) must be bit-identical and match the reference at the
    edges.  A shadowed accumulator declaration in the first-block kernel used
    to make the second k block read back nothing."""
    n = 560
    src = FMA_BIG_SRC.format(n=n)
    one = _mm_output(tmp_path, "mm_big_t1.cos", src, env={"COSMIC_THREADS": "1"})
    four = _mm_output(tmp_path, "mm_big_t4.cos", src, env={"COSMIC_THREADS": "4"})
    assert one == four, (one, four)
    pts = [(0, 0), (0, n - 1), (3, n - 5), (n - 4, n - 1), (n - 1, 0), (n - 7, 251 % n)]
    for got_s, (i, j) in zip(one.strip().splitlines(), pts):
        want = 0.0
        for k in range(n):
            want += (((i * 7 + k * 3) % 11) * 0.25 - 1.0) * (((k * 5 + j * 2) % 13) * 0.125 - 0.5)
        got = float(got_s)
        assert abs(got - want) <= 1e-9 * max(1.0, abs(want)), (i, j, got, want)
