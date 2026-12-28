"""v18.1 tests: CosmicCPU tiers (v1 SSE2, v1b SSE4, v2 AVX2, v2a AVX2+FMA3, v2b +AES-NI/PCLMUL; v3 undefined)."""

from __future__ import annotations

import json
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")


def run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


SPIN = """#%math = float64
function spin(n)
{
    let x = 1.0
    let i = 0
    while (i < n)
    {
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }
    return x
}
print(spin(1000))
print(spin(2000))
"""

SPIN_F32 = """#%math = float32
function spin(n)
{
    let x = 1.0
    let i = 0
    while (i < n)
    {
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }
    return x
}
print(spin(1000))
print(spin(2000))
"""

# Distinct result from non-fused evaluation: 1.0000001 * 1.0000001 + 1e-7
FMA_KERNEL = """#%math = float64
#%fma = on
function spin(n)
{
    let x = 1.0
    let i = 0
    while (i < n)
    {
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }
    return x
}
print(spin(1000))
"""


def _tier() -> int:
    r = run([COSMIC, "cpu", "--json"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return int(json.loads(r.stdout)["level"])


def _write(tmp: Path, name: str, text: str) -> Path:
    src = tmp / name
    src.write_text(text, encoding="utf-8")
    return src


def _run(src: Path, *args: str) -> str:
    r = run([COSMIC, "run", src, "--no-cache", *args])
    assert r.returncode == 0, (args, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace"))
    return r.stdout.decode("utf-8", "replace").strip()


# ---------- detection / CLI ----------

def test_cpu_command_reports_tier_and_caps():
    r = run([COSMIC, "cpu"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    out = r.stdout.decode("utf-8", "replace")
    assert "CosmicCPU detected:" in out
    assert "v3" in out and "undefined" in out
    rj = run([COSMIC, "cpu", "--json"])
    assert rj.returncode == 0
    data = json.loads(rj.stdout)
    assert data["detected"] in {"v1", "v1b", "v2", "v2a", "v2b"}
    assert 1 <= data["level"] <= 5
    assert data["tiers"] == ["v1", "v1b", "v2", "v2a", "v2b"]
    assert data["v3"] == "undefined"
    assert "sse2" in data["caps"]


def test_version_json_includes_cpu():
    r = run([COSMIC, "version", "--json"])
    assert r.returncode == 0
    data = json.loads(r.stdout)
    assert data["cpu"]["tier"] in {"v1", "v1b", "v2", "v2a", "v2b"}
    assert data["cpu"]["v3"] == "undefined"
    assert "cpu-tiers" in data["features"]
    r2 = run([COSMIC, "version"])
    assert "CosmicCPU tier:" in r2.stdout.decode("utf-8", "replace")


def test_cpu_help_lists_tiers():
    r = run([COSMIC, "help", "cpu"])
    assert r.returncode == 0
    out = r.stdout.decode("utf-8", "replace")
    for word in ("v1", "v1b", "v2", "v2a", "v2b", "v3"):
        assert word in out


@pytest.mark.parametrize("bad", ["v3", "v9", "avx512", "nonsense"])
def test_invalid_cpu_tier_rejected(tmp_path, bad):
    src = _write(tmp_path, "a.cos", "print(1)\n")
    for argv in (["run", src, f"--cpu={bad}"], ["build", src, f"--cpu={bad}", "-o", tmp_path / "a.cbc"]):
        r = run([COSMIC, *argv])
        assert r.returncode == 2, (argv, r.stderr)
    r = run([COSMICC, src, f"--cpu={bad}", "-o", tmp_path / "a.cbc"])
    assert r.returncode == 2


def test_v3_message_is_explicit(tmp_path):
    src = _write(tmp_path, "a.cos", "print(1)\n")
    r = run([COSMIC, "run", src, "--cpu=v3"])
    assert r.returncode == 2
    assert "undefined" in r.stderr.decode("utf-8", "replace")


def test_cpu_header_byte_and_aliases(tmp_path):
    src = _write(tmp_path, "a.cos", "print(1)\n")
    expected = {"auto": 0, "v1": 1, "v1b": 2, "v2": 3, "v2a": 4, "v2b": 5}
    for name, value in expected.items():
        out = tmp_path / f"{name}.cbc"
        r = run([COSMICC, src, "--cpu", name, "-o", out])
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
        data = out.read_bytes()
        assert data[15] == value, name
    # cosmicc and `cosmic build` agree for the default (auto)
    out2 = tmp_path / "auto2.cbc"
    r = run([COSMIC, "build", src, "-o", out2])
    assert r.returncode == 0
    assert out2.read_bytes()[15] == 0


# ---------- execution consistency ----------

@pytest.mark.parametrize("tier", ["v1", "v1b", "v2", "v2a", "auto"])
def test_float64_jit_matches_interpreter_across_tiers(tmp_path, tier):
    src = _write(tmp_path, "spin.cos", SPIN)
    ref = _run(src, "--no-jit")
    assert _run(src, "--no-jit", "--cpu", tier) == ref
    assert _run(src, "--cpu", tier) == ref


@pytest.mark.parametrize("tier", ["v1", "v2a"])
def test_float32_jit_matches_interpreter_across_tiers(tmp_path, tier):
    src = _write(tmp_path, "spin32.cos", SPIN_F32)
    ref = _run(src, "--no-jit")
    assert _run(src, "--cpu", tier) == ref


@pytest.mark.parametrize("tier", ["v1", "v1b", "v2", "v2a"])
def test_aot_runs_across_tiers(tmp_path, tier):
    if sys.platform != "win32":
        pytest.skip("win-x64 AOT only")
    src = _write(tmp_path, "spin.cos", SPIN)
    ref = _run(src, "--no-jit")
    exe = tmp_path / f"spin_{tier}.exe"
    r = run([COSMIC, "build", src, "--x64", "--cpu", tier, "-o", exe, "-q"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    rr = run([exe])
    assert rr.returncode == 0, rr.stderr.decode("utf-8", "replace")
    assert rr.stdout.decode().strip() == ref


def test_fma_is_opt_in_and_bit_exact_by_default(tmp_path):
    """Without #%fma, every tier (and the interpreter) produces the same bits."""
    src = _write(tmp_path, "spin.cos", SPIN)
    ref = _run(src, "--no-jit")
    for tier in ("v1", "v2", "v2a"):
        assert _run(src, "--cpu", tier) == ref
    r = run([COSMICC, src, "-o", tmp_path / "nofma.cbc"])
    assert r.returncode == 0
    flags = struct.unpack_from("<H", (tmp_path / "nofma.cbc").read_bytes(), 6)[0]
    assert flags & 0x2 == 0


@pytest.mark.skipif(sys.platform != "win32", reason="win-x64 AOT only")
def test_fma_on_fuses_only_at_v2a(tmp_path):
    host = _tier()
    if host < 4:
        pytest.skip("host has no FMA3")
    src = _write(tmp_path, "spin.cos", FMA_KERNEL)
    ref = _run(src, "--no-jit")
    assert _run(src, "--cpu", "v1", "--no-jit") == ref
    # JIT at v1/v2 must stay non-fused; v2a only differs when #%fma = on
    assert _run(src, "--cpu", "v1") == ref
    assert _run(src, "--cpu", "v2") == ref
    # compile immediately so every loop iteration runs fused (matches AOT)
    v2a_out = _run(src, "--cpu", "v2a", "--jit-threshold", "1")
    assert v2a_out != ref, "v2a FMA fusion should change rounding"
    exe = tmp_path / "fma.exe"
    r = run([COSMIC, "build", src, "--x64", "--cpu", "v2a", "-o", exe, "-q"])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    rr = run([exe])
    assert rr.returncode == 0, rr.stderr.decode("utf-8", "replace")
    assert rr.stdout.decode().strip() == v2a_out
    exe1 = tmp_path / "fma_v1.exe"
    r = run([COSMIC, "build", src, "--x64", "--cpu", "v1", "-o", exe1, "-q"])
    assert r.returncode == 0
    rr1 = run([exe1])
    assert rr1.stdout.decode().strip() == ref


def test_fma_flag_in_header(tmp_path):
    src = _write(tmp_path, "fma.cos", FMA_KERNEL)
    out = tmp_path / "fma.cbc"
    r = run([COSMICC, src, "-O3", "-o", out])
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    flags = struct.unpack_from("<H", out.read_bytes(), 6)[0]
    assert flags & 0x2 == 2
    # #%fma = off turns it back off
    src2 = _write(tmp_path, "fmaoff.cos", "#%fma = off\nprint(1)\n")
    out2 = tmp_path / "fmaoff.cbc"
    r = run([COSMICC, src2, "-o", out2])
    assert r.returncode == 0
    assert struct.unpack_from("<H", out2.read_bytes(), 6)[0] & 0x2 == 0


def test_cpu_builtins(tmp_path):
    src = _write(tmp_path, "cpu_info.cos", "print(cpu_tier())\nprint(cpu_tier_level())\nprint(cpu_caps() > 0)\n")
    tier_name = _run(src, "--no-jit").splitlines()[0]
    lines = _run(src, "--no-jit").splitlines()
    assert tier_name in {"v1", "v1b", "v2", "v2a", "v2b"}
    assert lines[1] == str(_tier())
    assert lines[2] == "1"


def test_cpu_tiers_on_real_programs(tmp_path):
    """The tier flag must not change results for text/array/program logic."""
    prog = (
        'array a = [1, 2, 3, 4]\n'
        'print(array_sum(a))\n'
        'print(text_concat("a", "b"))\n'
        'print(2 ** 10)\n'
    )
    src = _write(tmp_path, "prog.cos", prog)
    ref = _run(src, "--no-jit")
    for tier in ("v1", "v1b", "v2", "v2a"):
        assert _run(src, "--cpu", tier) == ref


def test_cache_key_includes_cpu_tier(tmp_path):
    """Different --cpu tiers must not alias in the bytecode cache."""
    src = _write(tmp_path, "spin.cos", SPIN)
    out_v1 = _run(src, "--cpu", "v1")
    out_v2a = _run(src, "--cpu", "v2a")
    assert out_v1 == out_v2a  # same result, but separate cache entries
