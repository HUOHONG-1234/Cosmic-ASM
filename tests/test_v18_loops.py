"""v18 tests: numeric loop register machine extensions.

Covers: >8 numeric locals (spill slots), loop unrolling on unconditional back
edges, deopt precision inside unrolled iterations, #%reassoc = on multi-
accumulator reduction, and interpreter/JIT/AOT agreement.
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")
COSMICVM = BUILD / ("cosmicvm.exe" if sys.platform == "win32" else "cosmicvm")


def run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def outputs(tmp: Path, source: str, name: str = "prog"):
    """Return (interpreter, jit, aot) stdout strings; asserts rc==0."""
    src = tmp / f"{name}.cos"
    src.write_text(source, encoding="utf-8")
    cbc = tmp / f"{name}.cbc"
    r = run([COSMICC, "-O2", src, "-o", cbc])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    interp = run([COSMIC, "run", cbc, "--no-cache", "--no-jit"])
    assert interp.returncode == 0, interp.stderr.decode("utf-8", "replace")
    jit = run([COSMIC, "run", cbc, "--no-cache", "--jit-threshold", "1"])
    assert jit.returncode == 0, jit.stderr.decode("utf-8", "replace")
    aot_out = None
    if sys.platform == "win32":
        exe = tmp / f"{name}.exe"
        r = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
        a = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
        assert a.returncode == 0, a.stderr.decode("utf-8", "replace")
        aot_out = a.stdout.decode().strip()
    return (interp.stdout.decode().strip(), jit.stdout.decode().strip(), aot_out)


MANY_LOCALS = """#%math = float64
function many(n)
{
    let a0 = 0.0
    let a1 = 0.0
    let a2 = 0.0
    let a3 = 0.0
    let a4 = 0.0
    let a5 = 0.0
    let a6 = 0.0
    let a7 = 0.0
    let a8 = 0.0
    let a9 = 0.0
    let a10 = 0.0
    let i = 0
    while (i < n)
    {
        set a0 = a0 + 1.0
        set a1 = a1 + 2.0
        set a2 = a2 + 3.0
        set a3 = a3 + 4.0
        set a4 = a4 + 5.0
        set a5 = a5 + 6.0
        set a6 = a6 + 7.0
        set a7 = a7 + 8.0
        set a8 = a8 + a0 * 0.5
        set a9 = a9 + a1 * 0.25
        set a10 = a10 + a8 - a9
        set i = i + 1
    }
    return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10
}
print(many(100))
"""


def test_more_than_eight_numeric_locals(tmp_path):
    interp, jit, aot = outputs(tmp_path, MANY_LOCALS)
    assert interp == jit == "8650"
    if aot is not None:
        assert aot == "8650"


def test_unroll_odd_iterations(tmp_path):
    src = """#%math = float64
function sum_arr(a, n)
{
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + a[i]
        set i = i + 1
    }
    return s
}
function run(n)
{
    let a = array_fill(n, 1.25)
    return sum_arr(a, n)
}
print(run(1))
print(run(2))
print(run(9))
print(run(0))
"""
    interp, jit, aot = outputs(tmp_path, src)
    assert interp.split() == jit.split() == ["1.25", "2.5", "11.25", "0"]
    if aot is not None:
        assert aot.split() == interp.split()


def test_deopt_division_by_zero_inside_unrolled_loop(tmp_path):
    src = """#%math = float64
function divloop(n)
{
    let a = [1.0, 2.0, 0.0, 4.0, 5.0, 6.0]
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + 10.0 / a[i]
        set i = i + 1
    }
    return s
}
print(divloop(2))
print(divloop(6))
"""
    src_path = tmp_path / "dz.cos"
    src_path.write_text(src, encoding="utf-8")
    results = []
    for args in (["--no-jit"], ["--jit-threshold", "1"]):
        r = run([COSMIC, "run", src_path, "--no-cache"] + args)
        results.append((r.returncode != 0, "division by zero" in (r.stdout + r.stderr).decode("utf-8", "replace")))
    assert results[0] == results[1] == (True, True)


def test_reassoc_off_is_bit_identical(tmp_path):
    src = """#%math = float64
#%precision = 17
function red(n)
{
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + 0.1
        set i = i + 1
    }
    return s
}
print(red(1000))
"""
    interp, jit, aot = outputs(tmp_path, src)
    assert interp == jit
    if aot is not None:
        assert aot == interp


def test_reassoc_on_allows_reordering(tmp_path):
    src_on = """#%math = float64
#%reassoc = on
#%precision = 17
function red(n)
{
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + 0.1
        set i = i + 1
    }
    return s
}
print(red(1000))
"""
    src_off = src_on.replace("#%reassoc = on", "#%reassoc = off")
    interp, jit, aot = outputs(tmp_path, src_on, name="on")
    off_interp, off_jit, _ = outputs(tmp_path, src_off, name="off")
    # strict IEEE (reassoc off) must agree across backends
    assert off_interp == off_jit
    # reassoc on may differ from strict order; value must stay within tolerance
    assert abs(float(interp) - 100.0) < 1e-9
    assert abs(float(jit) - 100.0) < 1e-9
    if aot is not None:
        assert abs(float(aot) - 100.0) < 1e-9


def test_reassoc_flag_in_cbc_header(tmp_path):
    src = tmp_path / "r.cos"
    src.write_text("#%reassoc = on\nprint(1)\n", encoding="utf-8")
    cbc = tmp_path / "r.cbc"
    assert run([COSMICC, src, "-o", cbc]).returncode == 0
    data = cbc.read_bytes()
    flags = data[6] | (data[7] << 8)
    assert flags & 0x0004


def test_stage0_stage1_reassoc_parity(tmp_path):
    stage1 = tmp_path / "stage1.cbc"
    asm = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
    r = run([COSMICC, asm, "-o", stage1])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    src = tmp_path / "p.cos"
    src.write_text("#%reassoc = on\n#%math = float64\nprint(1)\n", encoding="utf-8")
    a = tmp_path / "a.cbc"
    b = tmp_path / "b.cbc"
    assert run([COSMICC, src, "-o", a]).returncode == 0
    r = run([COSMICVM, stage1, "--", src, "-o", b])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert a.read_bytes() == b.read_bytes()

def test_fold_flag_in_cbc_header(tmp_path):
    src = tmp_path / "f.cos"
    src.write_text("#%reassoc = on\n#%fold = on\n#%threads = 3\nprint(1)\n", encoding="utf-8")
    cbc = tmp_path / "f.cbc"
    assert run([COSMICC, src, "-o", cbc]).returncode == 0
    data = cbc.read_bytes()
    flags = data[6] | (data[7] << 8)
    assert flags & 0x0010
    assert (data[74] | (data[75] << 8)) == 3


def test_fold_without_reassoc_is_rejected(tmp_path):
    src = tmp_path / "bad.cos"
    src.write_text("#%fold = on\nprint(1)\n", encoding="utf-8")
    r = run([COSMICC, src, "-o", tmp_path / "bad.cbc"])
    assert r.returncode != 0
    assert "requires '#%reassoc = on'" in r.stderr.decode("utf-8", "replace")


def test_stage0_stage1_fold_threads_parity(tmp_path):
    stage1 = tmp_path / "stage1.cbc"
    asm = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
    r = run([COSMICC, asm, "-o", stage1])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    src = tmp_path / "p.cos"
    src.write_text("#%reassoc = on\n#%fold = on\n#%threads = 3\n#%math = float64\nprint(1)\n",
                   encoding="utf-8")
    a = tmp_path / "a.cbc"
    b = tmp_path / "b.cbc"
    assert run([COSMICC, src, "-o", a]).returncode == 0
    r = run([COSMICVM, stage1, "--", src, "-o", b])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert a.read_bytes() == b.read_bytes()

FASTFLOAT_RED = """#%math = float64
#%precision = 17
{ff}function red(n)
{{
    let i = 0
    let s = 0.0
    while (i < n)
    {{
        set s = s + 0.1 * i * 0.01
        set i = i + 1
    }}
    return s
}}
var r = red(1000)
print(r)
"""


def test_fastfloat_sets_fma_and_reassoc(tmp_path):
    src = tmp_path / "ff.cos"
    src.write_text("#%fastfloat = on\nprint(1)\n", encoding="utf-8")
    cbc = tmp_path / "ff.cbc"
    r = run([COSMICC, src, "-o", cbc])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    data = cbc.read_bytes()
    flags = data[6] | (data[7] << 8)
    assert flags & 0x0002, flags   # CBC_FLAG_FMA
    assert flags & 0x0004, flags   # CBC_FLAG_REASSOC


def test_fastfloat_matches_fma_plus_reassoc(tmp_path):
    (tmp_path / "ff_a.cos").write_text(FASTFLOAT_RED.format(ff="#%fastfloat = on\n"), encoding="utf-8")
    (tmp_path / "ff_b.cos").write_text(FASTFLOAT_RED.format(ff="#%fma = on\n#%reassoc = on\n"), encoding="utf-8")
    outs = []
    for tag in ("a", "b"):
        cbc = tmp_path / f"{tag}.cbc"
        r = run([COSMICC, "-O2", tmp_path / f"ff_{tag}.cos", "-o", cbc])
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
        rr = run([COSMIC, "run", cbc, "--no-cache", "--no-jit"])
        assert rr.returncode == 0, rr.stderr.decode("utf-8", "replace")
        outs.append(rr.stdout.decode().strip())
    assert outs[0] == outs[1]


def test_fastfloat_off_clears_flags(tmp_path):
    src = tmp_path / "ffoff.cos"
    src.write_text("#%fastfloat = on\n#%fastfloat = off\nprint(1)\n", encoding="utf-8")
    cbc = tmp_path / "ffoff.cbc"
    r = run([COSMICC, src, "-o", cbc])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    data = cbc.read_bytes()
    flags = data[6] | (data[7] << 8)
    assert not (flags & 0x0006), flags


def test_fastfloat_invalid_rejected(tmp_path):
    src = tmp_path / "ffbad.cos"
    src.write_text("#%fastfloat = maybe\n", encoding="utf-8")
    r = run([COSMICC, src, "-o", tmp_path / "ffbad.cbc"])
    assert r.returncode != 0
    assert "fastfloat" in r.stderr.decode("utf-8", "replace")


def test_fastfloat_implies_reassoc_for_fold(tmp_path):
    src = tmp_path / "fffold.cos"
    src.write_text("#%fastfloat = on\n#%fold = on\nprint(1)\n", encoding="utf-8")
    r = run([COSMICC, src, "-o", tmp_path / "fffold.cbc"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")


def test_stage0_stage1_fastfloat_parity(tmp_path):
    stage1 = tmp_path / "stage1.cbc"
    asm = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
    r = run([COSMICC, asm, "-o", stage1])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    src = tmp_path / "p.cos"
    src.write_text("#%fastfloat = on\n#%math = float64\nprint(1.5)\n", encoding="utf-8")
    a = tmp_path / "a.cbc"
    b = tmp_path / "b.cbc"
    assert run([COSMICC, src, "-o", a]).returncode == 0
    r = run([COSMICVM, stage1, "--", src, "-o", b])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    assert a.read_bytes() == b.read_bytes()
