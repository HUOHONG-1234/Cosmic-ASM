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
    """#%reassoc enables the affine / nested-map / nested-reduction closed forms."""
    outs = _run_backends(tmp_path, "closed",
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
    # exact cases: spin(0), spin_linear(7), overflow, zero-rep / zero-trip loops
    assert vi[1] == 1.0 and abs(vi[2] - 1.0000002) < 1e-12 and vi[3] == 4.5
    assert vi[5] == float("inf")
    assert vi[6] == 0.0 and vi[11] == 0.0 and vi[10] == 1.0
    # a[0] after 5 affine maps: 0.5 -> 1.5*0.5+0.25 -> ... closed form
    assert abs(vi[7] - (0.5 * 1.5 ** 5 + 0.25 * (1.5 ** 5 - 1) / 0.5)) < 1e-9


def test_closed_form_needs_reassoc(tmp_path):
    """Default mode must never take the closed form: parity with the interpreter."""
    outs = _run_backends(tmp_path, "closed_ieee", CLOSED_FORM_SRC.format(extra=""))
    assert outs[0] == outs[1]
    if len(outs) == 3:
        assert outs[0] == outs[2]
