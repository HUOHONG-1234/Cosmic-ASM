"""v22.1 tests: fast typed loop compiler parity across interp, JIT and AOT."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT)


def native_aot_available() -> bool:
    """The x64 AOT backend emits PE on Windows and ELF on Linux."""
    return sys.platform == "win32" or sys.platform.startswith("linux")


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def _run_backends(tmp_path: Path, name: str, src_text: str, *, optin: bool = False):
    src = tmp_path / f"{name}.cos"
    src.write_text(src_text, encoding="utf-8")
    ri = run([COSMIC, "run", src, "--no-cache", "--no-jit", "-O2"])
    assert ri.returncode == 0, err_text(ri)
    rj = run([COSMIC, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    assert rj.returncode == 0, err_text(rj)
    outs = [out_text(ri).strip().splitlines(), out_text(rj).strip().splitlines()]
    if native_aot_available():
        exe = tmp_path / f"{name}.exe"
        rb = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
        assert rb.returncode == 0, err_text(rb)
        ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
        assert ra.returncode == 0, err_text(ra)
        outs.append(out_text(ra).strip().splitlines())
    if not optin:
        assert outs[0] == outs[1], outs
        if len(outs) == 3:
            assert outs[0] == outs[2], outs
    return outs


LOOPS_SRC = """#%math = float64
{extra}function leaf(x, y)
{{
    return x * 1.0000001 + y
}}
function rsum(a, n)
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
function rdot(a, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + a[i] * 1.5
        set i = i + 1
    }}
    return s
}}
function rmap(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = a[i] * 1.5 + 0.25
        set i = i + 1
    }}
    return i
}}
function rcall(n)
{{
    let s = 1.0
    let i = 0
    while (i < n)
    {{
        set s = leaf(s, 0.0000001)
        set i = i + 1
    }}
    return s
}}
function rcount(a, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + a[i]
        set i = i + 1
    }}
    return i
}}
function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.5
        set i = i + 1
    }}
    return a
}}
array a = fill(257)
print(rsum(a, 257))
print(rdot(a, 257))
print(rmap(a, 257))
print(a[37])
print(a[256])
print(rcall(100000))
print(rcount(a, 256))
print(rcount(a, 257))
"""


def test_typed_loop_kernels_default_parity(tmp_path):
    outs = _run_backends(tmp_path, "loops", LOOPS_SRC.format(extra=""))
    vals = [float(x) for x in outs[0]]
    assert len(vals) == 8
    assert abs(vals[0] - sum((i + 1) * 0.5 for i in range(257))) < 1e-9
    assert abs(vals[2] - 257.0) < 1e-9
    assert vals[6] == 256.0 and vals[7] == 257.0


def test_typed_loop_kernels_optin_tolerance(tmp_path):
    outs = _run_backends(tmp_path, "loops_opt", LOOPS_SRC.format(extra="#%reassoc = on\n#%fma = on\n"),
                         optin=True)
    vi = [float(x) for x in outs[0]]
    for other in outs[1:]:
        vo = [float(x) for x in other]
        assert len(vo) == len(vi)
        for a, b in zip(vi, vo):
            assert abs(a - b) <= 1e-4 * max(1.0, abs(a)), (a, b)


BRANCH_SRC = """#%math = int64
function kernel(n)
{
    let s = 0
    let i = 0
    while (i < n)
    {
        if ((i & 3) == 0)
        {
            set s = s + i
        }
        else
        {
            set s = s + 1
        }
        set i = i + 1
    }
    return s
}
print(kernel(4096))
"""


def test_branch_loop_parity(tmp_path):
    outs = _run_backends(tmp_path, "branch", BRANCH_SRC)
    assert outs[0] == ["2098176"]


F32_SRC = """#%math = float32
{extra}function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.5
        set i = i + 1
    }}
    return a
}}
function kernel(a, n, reps)
{{
    let s = 0.0
    let r = 0
    while (r < reps)
    {{
        let i = 0
        while (i < n)
        {{
            set s = s + a[i]
            set i = i + 1
        }}
        set r = r + 1
    }}
    return s
}}
array a = fill(1000)
print(kernel(a, 1000, 2))
"""


def test_f32_reduction_optin_reassociation(tmp_path):
    outs = _run_backends(tmp_path, "f32sum", F32_SRC.format(extra=""))
    assert outs[0] == outs[1]
    if len(outs) == 3:
        assert outs[0] == outs[2]
    outs_opt = _run_backends(tmp_path, "f32sum_opt",
                             F32_SRC.format(extra="#%reassoc = on\n#%fma = on\n"), optin=True)
    base = float(outs[0][0])
    for line in outs_opt[1:]:
        got = float(line[0])
        assert abs(got - base) <= 1e-4 * max(1.0, abs(base)), (got, base)

CLOSED_FORM_SRC = """#%math = float64
{extra}function leaf(x, y)
{{
    return x * 1.0000001 + y
}}
function spin(n)
{{
    let x = 1.0
    let i = 0
    while (i < n)
    {{
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }}
    return x
}}
function spin_linear(n)
{{
    let x = 1.0
    let i = 0
    while (i < n)
    {{
        set x = x + 0.5
        set i = i + 1
    }}
    return x
}}
function spin_leaf(n)
{{
    let x = 1.0
    let i = 0
    while (i < n)
    {{
        set x = leaf(x, 0.0000001)
        set i = i + 1
    }}
    return x
}}
function spin_overflow(n)
{{
    let x = 1.0
    let i = 0
    while (i < n)
    {{
        set x = x * 1e300 + 1e300
        set i = i + 1
    }}
    return x
}}
function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.5
        set i = i + 1
    }}
    return a
}}
function rmap(a, n, reps)
{{
    let s = 0.0
    let r = 0
    while (r < reps)
    {{
        let i = 0
        while (i < n)
        {{
            set a[i] = a[i] * 1.5 + 0.25
            set i = i + 1
        }}
        set r = r + 1
    }}
    return s
}}
function rdot(a, n, reps)
{{
    let s = 1.0
    let r = 0
    while (r < reps)
    {{
        let i = 0
        while (i < n)
        {{
            set s = s + a[i] * 1.5
            set i = i + 1
        }}
        set r = r + 1
    }}
    return s
}}
array a = fill(64)
print(spin(1000))
print(spin(0))
print(spin(1))
print(spin_linear(7))
print(spin_leaf(1000))
print(spin_overflow(3))
print(rmap(a, 64, 5))
print(a[0])
print(a[63])
print(rdot(a, 64, 5))
print(rdot(a, 0, 5))
print(rmap(a, 64, 0))
"""


def test_closed_form_loops_optin(tmp_path):
    """#%fold enables the affine / nested-map / nested-reduction closed forms."""
    outs = _run_backends(tmp_path, "closed",
                         CLOSED_FORM_SRC.format(extra="#%reassoc = on\n#%fold = on\n#%fma = on\n"),
                         optin=True)
    vi = [float(x) for x in outs[0]]
    for other in outs[1:]:
        vo = [float(x) for x in other]
        assert len(vo) == len(vi)
        for x, y in zip(vi, vo):
            if x != x or y != y or abs(x) == float("inf") or abs(y) == float("inf"):
                assert str(x) == str(y), (x, y)
                continue
            assert abs(x - y) <= 1e-4 * max(1.0, abs(x)), (x, y)
    # exact cases: spin(0), spin_linear(7), overflow, zero-rep / zero-trip loops
    assert vi[1] == 1.0 and abs(vi[2] - 1.0000002) < 1e-12 and vi[3] == 4.5
    assert vi[5] == float("inf")
    assert vi[6] == 0.0 and vi[11] == 0.0 and vi[10] == 1.0
    # a[0] after 5 affine maps: 0.5 -> 1.5*0.5+0.25 -> ... closed form
    assert abs(vi[7] - (0.5 * 1.5 ** 5 + 0.25 * (1.5 ** 5 - 1) / 0.5)) < 1e-9


def test_closed_form_needs_fold(tmp_path):
    """Default and #%reassoc-only modes must never take the closed form."""
    outs = _run_backends(tmp_path, "closed_ieee", CLOSED_FORM_SRC.format(extra=""))
    assert outs[0] == outs[1]
    if len(outs) == 3:
        assert outs[0] == outs[2]
    outs = _run_backends(tmp_path, "closed_reassoc_only",
                         CLOSED_FORM_SRC.format(extra="#%reassoc = on\n#%fma = on\n"),
                         optin=True)
    vi = [float(x) for x in outs[0]]
    for other in outs[1:]:
        vo = [float(x) for x in other]
        assert len(vo) == len(vi)
        for x, y in zip(vi, vo):
            if x != x or y != y or abs(x) == float("inf") or abs(y) == float("inf"):
                assert str(x) == str(y), (x, y)
                continue
            assert abs(x - y) <= 1e-4 * max(1.0, abs(x)), (x, y)


def test_fold_requires_reassoc(tmp_path):
    src = tmp_path / "fold_alone.cos"
    src.write_text("#%fold = on\nvar x = 1\n", encoding="utf-8")
    r = run([COSMIC, "check", src])
    assert r.returncode != 0
    assert "requires '#%reassoc = on'" in err_text(r), err_text(r)

BRANCH_VARIANTS_SRC = """#%math = int64
function kb3(n)
{{
    let s = 0
    let i = 0
    while (i < n)
    {{
        if ((i & 3) == 0)
        {{
            set s = s + i
        }}
        else
        {{
            set s = s + 3
        }}
        set i = i + 1
    }}
    return s
}}
function kif(n)
{{
    let s = 0
    let x = 7
    let i = 0
    while (i < n)
    {{
        if (i < 5)
        {{
            set s = s + x
        }}
        else
        {{
            set s = s + 100
        }}
        set i = i + 1
    }}
    return s
}}
function kif2(n)
{{
    let s = 0
    let x = 7
    let y = 11
    let i = 0
    while (i < n)
    {{
        if ((i & 1) == 0)
        {{
            set s = s + x
        }}
        else
        {{
            set s = s + y
        }}
        set i = i + 1
    }}
    return s
}}
print(kb3(0))
print(kb3(1))
print(kb3(2))
print(kb3(5))
print(kb3(15))
print(kb3(16))
print(kb3(17))
print(kb3(33))
print(kb3(1000))
print(kif(0))
print(kif(12))
print(kif(1000))
print(kif2(0))
print(kif2(7))
print(kif2(1000))
"""


def test_branch_vector_and_branchless_diamond_parity(tmp_path):
    """branch: AVX2 integer vector path (c != 1, tails) + general if/else CMOV diamond."""
    outs = _run_backends(tmp_path, "branch_variants", BRANCH_VARIANTS_SRC.format(extra=""))
    assert outs[0] == outs[1], (outs[0], outs[1])
    if len(outs) == 3:
        assert outs[0] == outs[2], (outs[0], outs[2])
    vals = [int(x) for x in outs[0]]
    # kb3(16): i in 0..15; lanes 0,4,8,12 add i, the other 12 add 3
    assert vals[5] == (0 + 4 + 8 + 12) + 12 * 3
    assert vals[6] == vals[5] + 16
    assert vals[7] == (0 + 4 + 8 + 12 + 16 + 20 + 24 + 28 + 32) + 24 * 3
    assert vals[8] == sum(i for i in range(1000) if i % 4 == 0) + 3 * sum(1 for i in range(1000) if i % 4)
    assert vals[10] == 5 * 7 + 7 * 100
    assert vals[11] == 5 * 7 + 995 * 100
    assert vals[13] == 4 * 7 + 3 * 11
    assert vals[14] == 500 * 7 + 500 * 11


NUMERIC_FAMILY_SRC = """#%math = float64
{extra}function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.37 - 5.1
        set i = i + 1
    }}
    return a
}}
function fillb(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = 1.25 - i * 0.11
        set i = i + 1
    }}
    return a
}}
function fillp(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.37 + 0.1
        set i = i + 1
    }}
    return a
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
function add2(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] + b[i]
        set i = i + 1
    }}
    return i
}}
function mul2(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] * b[i]
        set i = i + 1
    }}
    return i
}}
function scaled(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] * 1.5 + b[i]
        set i = i + 1
    }}
    return i
}}
function axpy(y, x, n)
{{
    let i = 0
    while (i < n)
    {{
        set y[i] = y[i] + 0.25 * x[i]
        set i = i + 1
    }}
    return i
}}
function dot2(a, b, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + a[i] * b[i]
        set i = i + 1
    }}
    return s
}}
function uabs(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = abs(a[i])
        set i = i + 1
    }}
    return i
}}
function ufloor(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = floor(a[i])
        set i = i + 1
    }}
    return i
}}
function uceil(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = ceil(a[i])
        set i = i + 1
    }}
    return i
}}
function usqrt(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = sqrt(a[i])
        set i = i + 1
    }}
    return i
}}
array a = fill(301)
array b = fillb(301)
array o = array_fill(301, 0.0)
add2(o, a, b, 301)
print(sum(o, 301))
print(sum(o, 17))
print(sum(o, 3))
print(sum(o, 0))
mul2(o, a, b, 301)
print(sum(o, 301))
scaled(o, a, b, 301)
print(sum(o, 301))
array y = fill(301)
axpy(y, a, 301)
print(sum(y, 301))
axpy(y, y, 301)
print(sum(y, 301))
print(dot2(a, b, 301))
print(dot2(a, b, 17))
print(dot2(a, b, 3))
print(dot2(a, a, 301))
array u = fill(301)
uabs(u, 301)
print(sum(u, 301))
array v = fill(301)
ufloor(v, 301)
print(sum(v, 301))
array w = fill(301)
uceil(w, 301)
print(sum(w, 301))
array q = fillp(301)
usqrt(q, 301)
print(sum(q, 301))
"""


def test_numeric_family_default_parity(tmp_path):
    """v22.4: dot2 / two-array maps / axpy / unary maps, strict IEEE parity + values."""
    import math

    outs = _run_backends(tmp_path, "numfam", NUMERIC_FAMILY_SRC.format(extra=""))
    vals = [float(x) for x in outs[0]]
    av = [(i + 1) * 0.37 - 5.1 for i in range(301)]
    bv = [1.25 - i * 0.11 for i in range(301)]
    qv = [(i + 1) * 0.37 + 0.1 for i in range(301)]
    add2 = sum(x + y for x, y in zip(av, bv))
    dot2 = sum(x * y for x, y in zip(av, bv))
    assert abs(vals[0] - add2) <= 1e-6
    assert abs(vals[4] - sum(x * y for x, y in zip(av, bv))) <= 1e-6
    assert abs(vals[5] - sum(x * 1.5 + y for x, y in zip(av, bv))) <= 1e-6
    y1 = [x + 0.25 * z for x, z in zip(av, av)]
    assert abs(vals[6] - sum(y1)) <= 1e-6
    y2 = [x + 0.25 * x for x in y1]
    assert abs(vals[7] - sum(y2)) <= 1e-6
    assert abs(vals[8] - dot2) <= 1e-6
    assert abs(vals[12] - sum(abs(x) for x in av)) <= 1e-9
    assert abs(vals[13] - sum(math.floor(x) for x in av)) <= 1e-9
    assert abs(vals[14] - sum(math.ceil(x) for x in av)) <= 1e-9
    assert abs(vals[15] - sum(math.sqrt(x) for x in qv)) <= 1e-9


def test_numeric_family_optin_reassociation(tmp_path):
    outs = _run_backends(tmp_path, "numfam_opt",
                         NUMERIC_FAMILY_SRC.format(extra="#%reassoc = on\n#%fma = on\n"),
                         optin=True)
    base = [float(x) for x in outs[0]]
    assert len(base) == 16
    for other in outs[1:]:
        got = [float(x) for x in other]
        assert len(got) == len(base)
        for i, (x, y) in enumerate(zip(base, got)):
            assert abs(x - y) <= 1e-4 * max(1.0, abs(x)), (i, x, y)


F32_FAMILY_SRC = """#%math = float32
{extra}function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.37 - 5.1
        set i = i + 1
    }}
    return a
}}
function fillb(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = 1.25 - i * 0.11
        set i = i + 1
    }}
    return a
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
function dotk(a, n)
{{
    let s = 0.0
    let i = 0
    while (i < n)
    {{
        set s = s + a[i] * 1.3
        set i = i + 1
    }}
    return s
}}
function rmap(a, n)
{{
    let i = 0
    while (i < n)
    {{
        set a[i] = a[i] * 1.3 + 0.7
        set i = i + 1
    }}
    return i
}}
function add2(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] + b[i]
        set i = i + 1
    }}
    return i
}}
function mul2(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] * b[i]
        set i = i + 1
    }}
    return i
}}
function scaled(out, a, b, n)
{{
    let i = 0
    while (i < n)
    {{
        set out[i] = a[i] * 1.5 + b[i]
        set i = i + 1
    }}
    return i
}}
function axpy(y, x, n)
{{
    let i = 0
    while (i < n)
    {{
        set y[i] = y[i] + 0.25 * x[i]
        set i = i + 1
    }}
    return i
}}
array a = fill(1003)
array b = fillb(1003)
print(sum(a, 1003))
print(sum(a, 1000))
print(dotk(a, 1003))
print(dotk(a, 1000))
array m = fill(37)
rmap(m, 37)
print(sum(m, 37))
array o = array_fill(37, 0.0)
add2(o, a, b, 37)
print(sum(o, 37))
mul2(o, a, b, 37)
print(sum(o, 37))
scaled(o, a, b, 37)
print(sum(o, 37))
array y = fill(37)
axpy(y, a, 37)
print(sum(y, 37))
print(sum(o, 3))
print(sum(y, 0))
"""


def test_f32_family_default_parity(tmp_path):
    outs = _run_backends(tmp_path, "f32fam", F32_FAMILY_SRC.format(extra=""))
    assert len(outs[0]) == 11
    # rmap in float32: first element 0.37*1.3+0.7 -> 1.181 (float32)
    assert abs(float(outs[0][4]) - 118.73299407959) < 1e-6


def test_f32_family_optin_reassociation(tmp_path):
    outs = _run_backends(tmp_path, "f32fam_opt",
                         F32_FAMILY_SRC.format(extra="#%reassoc = on\n#%fma = on\n"),
                         optin=True)
    base = [float(x) for x in outs[0]]
    assert len(base) == 11
    for other in outs[1:]:
        got = [float(x) for x in other]
        assert len(got) == len(base)
        for i, (x, y) in enumerate(zip(base, got)):
            assert abs(x - y) <= 1e-4 * max(1.0, abs(x)), (i, x, y)