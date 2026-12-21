"""v14 (M4): strict mode tests (compile-time + runtime + CLI + header flag).

Strict mode is opt-in via ``#%strict = on`` or ``--strict``. Compile-time
rules are checked in both the C stage0 compiler and the self-hosted stage1
compiler; runtime checks fire whenever the CBC1 header carries
CBC_FLAG_STRICT (0x0001) or when ``cosmic run --strict`` overrides it.
"""

from __future__ import annotations

import re
import subprocess
import sys

import pytest

from native_support import (
    COSMIC,
    COSMICC,
    COSMICVM,
    ROOT,
    run_cmd,
    run_source,
)

ASM = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
HEADER_FLAGS_OFF = 6


def _diag(r: subprocess.CompletedProcess) -> list[tuple[str, int]]:
    text = (r.stdout or "") + "\n" + (r.stderr or "")
    out: list[tuple[str, int]] = []
    for m in re.finditer(r"error: ([^\r\n]+)[\r\n]+\s*-->\s*(.+?):(\d+)", text):
        out.append((m.group(1).strip(), int(m.group(3))))
    return out


@pytest.fixture(scope="module")
def stage1(tmp_path_factory):
    if not COSMICC.is_file() or not COSMICVM.is_file() or not ASM.is_file():
        pytest.skip("native toolchain not built")
    d = tmp_path_factory.mktemp("strict_stage1")
    out = d / "stage1.cbc"
    r = run_cmd([str(COSMICC), "-O0", str(ASM), "-o", str(out)], timeout=300)
    if r.returncode != 0:
        pytest.skip("cannot bootstrap stage1: " + r.stderr[:200])
    return out


def _compile_stage0(source: str, tmp_path, level: int = 0, strict: bool = False,
                    name: str = "prog.cos"):
    src = tmp_path / name
    src.write_text(source, encoding="utf-8")
    out = tmp_path / (name + f".o{level}.cbc")
    cmd = [str(COSMICC), f"-O{level}"]
    if strict:
        cmd.append("--strict")
    cmd += [str(src), "-o", str(out)]
    r = run_cmd(cmd)
    return r, out


def _compile_stage1(source: str, tmp_path, stage1, level: int = 0, strict: bool = False,
                    name: str = "prog.cos"):
    src = tmp_path / name
    src.write_text(source, encoding="utf-8")
    out = tmp_path / (name + f".s1.o{level}.cbc")
    cmd = [str(COSMICVM), str(stage1), "--", f"-O{level}"]
    if strict:
        cmd.append("--strict")
    cmd += [str(src), "-o", str(out)]
    r = run_cmd(cmd)
    return r, out


# --------------------------------------------------------------------------
# Opt-in / header flag / CLI
# --------------------------------------------------------------------------
def test_strict_is_opt_in_and_header_flag(tmp_path):
    plain = "print(1 + 2)\n"
    r, out = _compile_stage0(plain, tmp_path, name="plain.cos")
    assert r.returncode == 0, r.stderr
    assert out.read_bytes()[HEADER_FLAGS_OFF] == 0

    strict = "#%strict = on\nprint(1 + 2)\n"
    r, out = _compile_stage0(strict, tmp_path, name="strict.cos")
    assert r.returncode == 0, r.stderr
    assert out.read_bytes()[HEADER_FLAGS_OFF] == 1

    # CLI --strict overrides an explicit `= off`.
    r, out = _compile_stage0("#%strict = off\nprint(1 + 2)\n", tmp_path, strict=True, name="cli.cos")
    assert r.returncode == 0, r.stderr
    assert out.read_bytes()[HEADER_FLAGS_OFF] == 1
    r, out = _compile_stage0("#%strict = off\nprint(1 + 2)\n", tmp_path, name="off.cos")
    assert r.returncode == 0, r.stderr
    assert out.read_bytes()[HEADER_FLAGS_OFF] == 0


def test_strict_cli_and_json_diagnostics(tmp_path):
    src = tmp_path / "bad.cos"
    src.write_text("#%strict = on\nprint(1 / 0)\n", encoding="utf-8")
    r = run_cmd([str(COSMICC), "--check", "--json", str(src)])
    assert r.returncode == 1
    assert '"message":"strict: division by literal zero"' in r.stdout
    assert '"line":2' in r.stdout
    r = run_cmd([str(COSMIC), "check", "--strict", "--json", str(src)])
    assert r.returncode == 1
    assert "strict: division by literal zero" in r.stdout
    r = run_cmd([str(COSMIC), "check", "--strict", str(src)])
    assert r.returncode == 1 and "strict: division by literal zero" in r.stderr
    r = run_cmd([str(COSMIC), "build", "--strict", str(src), "-o", str(tmp_path / "bad.cbc")])
    assert r.returncode == 1 and "strict: division by literal zero" in r.stderr
    r = run_cmd([str(COSMIC), "run", "--no-cache", "--strict", str(src)])
    assert r.returncode == 1 and "strict: division by literal zero" in r.stderr
    # --strict also documents itself in the command help.
    for cmd in ("run", "build", "check"):
        r = run_cmd([str(COSMIC), cmd, "--help"])
        assert "--strict" in r.stdout, cmd
    r = run_cmd([str(COSMICC), "--help"])
    assert "--strict" in r.stdout


# --------------------------------------------------------------------------
# Allowed strict programs
# --------------------------------------------------------------------------
def test_strict_valid_program_all_backends(tmp_path):
    src = """#%strict = on
var G = 10
function f(a)
{
    let x = a + 1
    if (x > 5)
    {
        set x = x + 1
    }
    else
    {
        set x = x - 1
    }
    return x
}
print(f(G))
print(<{G}>)
"""
    for opt in (0, 1, 2):
        r = run_source(src, tmp_path=tmp_path, opt=opt, name="ok.cos", jit=True)
        assert r.returncode == 0, (opt, r.stderr)
        assert r.stdout.replace("\r\n", "\n") == "12\n10\n"
        r = run_source(src, tmp_path=tmp_path, opt=opt, name="ok.cos", jit=False)
        assert r.returncode == 0, (opt, r.stderr)
        assert r.stdout.replace("\r\n", "\n") == "12\n10\n"

    # strict bytecode executed directly by cosmicvm (header flag drives runtime)
    _, out = _compile_stage0(src, tmp_path, name="ok2.cos")
    r = run_cmd([str(COSMICVM), str(out)])
    assert r.returncode == 0 and r.stdout.replace("\r\n", "\n") == "12\n10\n"

    # AOT executable carries the header flag inside its embedded bytecode
    if sys.platform.startswith("win"):
        exe = tmp_path / "ok.exe"
        r = run_cmd([str(COSMIC), "build", "--strict", "--x64", str(tmp_path / "ok2.cos"), "-o", str(exe)],
                    timeout=120)
        assert r.returncode == 0, r.stderr
        r = run_cmd([str(exe)])
        assert r.returncode == 0 and r.stdout.replace("\r\n", "\n") == "12\n10\n"


def test_strict_allows_integer_bitwise_and_valid_to_number(tmp_path):
    src = """#%strict = on
#%math = int64
print(5 & 3)
print(5 | 2)
print(5 ^ 1)
print(1 << 4)
print(-8 >> 1)
print(~5)
print(to_number("42"))
print(to_number("-1.5"))
"""
    r = run_source(src, tmp_path=tmp_path, opt=0, name="bits.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout.replace("\r\n", "\n") == "1\n7\n4\n16\n-4\n-6\n42\n-1.5\n"


# --------------------------------------------------------------------------
# Compile-time rejection rules
# --------------------------------------------------------------------------
STATIC_REJECTIONS = [
    ("kill", "#%strict = on\nkill{x} -force\n", "strict: kill is forbidden", 2),
    ("gc_pin", "#%strict = on\ngc_pin({x})\n", "strict: gc_pin is forbidden", 2),
    ("gc_unpin", "#%strict = on\ngc_unpin({x})\n", "strict: gc_unpin is forbidden", 2),
    ("the_world", "#%strict = on\nThe_world(stop)\n", "strict: The_world is forbidden", 2),
    ("calldll", "#%strict = on\ncalldll(kernel32)\n", "strict: calldll is forbidden", 2),
    ("cdll", "#%strict = on\ncdll = status (kernel32)\n", "strict: cdll is forbidden", 2),
    ("memory_arena", "#%strict = on\n#%memory = arena\nprint(1)\n", "strict: #%memory = arena is forbidden", 2),
    ("memory_static", "#%strict = on\n#%memory = static\nprint(1)\n", "strict: #%memory = static is forbidden", 2),
    ("gc_none", "#%strict = on\n#gc = none\nprint(1)\n", "strict: #gc = none is forbidden", 2),
    ("dll", "#%strict = on\n#dll\nprint(1)\n", "strict: #dll is forbidden", 2),
    ("extern", "#%strict = on\n#extern puts(a) -> int\n", "strict: extern is forbidden", 2),
    ("bit_and_float", "#%strict = on\nprint(5 & 3)\n", "strict: bitwise operator requires an integer math mode", 2),
    ("bit_or_float", "#%strict = on\nprint(5 | 3)\n", "strict: bitwise operator requires an integer math mode", 2),
    ("bit_xor_float", "#%strict = on\nprint(5 ^ 3)\n", "strict: bitwise operator requires an integer math mode", 2),
    ("bit_not_float", "#%strict = on\nprint(~5)\n", "strict: bitwise operator requires an integer math mode", 2),
    ("shift_float", "#%strict = on\nprint(5 << 2)\n", "strict: bitwise operator requires an integer math mode", 2),
    ("bit_complex", "#%strict = on\n#%math = complex\nprint(5 & 3)\n", "strict: bitwise operator requires an integer math mode", 3),
    ("div_zero", "#%strict = on\nprint(1 / 0)\n", "strict: division by literal zero", 2),
    ("idiv_zero", "#%strict = on\n#%math = int64\nmath_run 1 // 0 = ? -int64\n",
     "strict: division by literal zero", 3),
    ("mod_zero", "#%strict = on\n#%math = int64\nmath_run 11 % 0 = ? -int64\n",
     "strict: division by literal zero", 3),
    ("shift_64", "#%strict = on\n#%math = int64\nmath_run 1 << 64 = ? -int64\n",
     "strict: shift count literal out of range", 3),
    ("shift_neg", "#%strict = on\n#%math = int64\nmath_run 1 >> -1 = ? -int64\n",
     "strict: shift count literal out of range", 3),
    ("bigint_slash", "#%strict = on\n#%math = bigint\nmath_run 4 / 2 = ? -bigint\n",
     "strict: '/' is not allowed in bigint mode", 3),
    ("text_plus", '#%strict = on\nprint("a" + 1)\n',
     "strict: text literal used in arithmetic or bitwise expression", 2),
    ("text_mul", '#%strict = on\nprint(2 * "a")\n',
     "strict: text literal used in arithmetic or bitwise expression", 2),
    ("text_shift", '#%strict = on\n#%math = int64\nmath_run "a" << 1 = ? -int64\n',
     "strict: text literal used in arithmetic or bitwise expression", 3),
    ("to_number_bad", '#%strict = on\nprint(to_number("abc"))\n',
     "strict: to_number literal is not numeric", 2),
    ("soft_missing", '#%strict = on\nprint (<{missing}>)\n',
     "strict: global variable 'missing' is read but never assigned", 2),
    ("global_undefined", "#%strict = on\nprint(missing_global)\n",
     "strict: global variable 'missing_global' is read but never assigned", 2),
    ("local_uninit", """#%strict = on
function f(flag)
{
    if (flag)
    {
        let x = 1
    }
    return x
}
print(f(0))
""", "strict: local variable 'x' may be uninitialized", 8),
    ("invalid_directive", "#%strict = maybe\nprint(1)\n", "invalid #%strict value", 1),
]


@pytest.mark.parametrize("case", STATIC_REJECTIONS, ids=[c[0] for c in STATIC_REJECTIONS])
def test_strict_static_rejections_stage0(case, tmp_path):
    _, src, needle, line = case
    for level in (0, 1, 2):
        r, _ = _compile_stage0(src, tmp_path, level=level, name=f"{case[0]}_{level}.cos")
        assert r.returncode == 1, (level, r.stdout, r.stderr)
        diags = _diag(r)
        assert (needle, line) in diags, (level, diags, r.stderr)


def test_strict_stage1_matches_stage0(stage1, tmp_path):
    for case in STATIC_REJECTIONS:
        name, src, needle, line = case
        r0, _ = _compile_stage0(src, tmp_path, name=f"s0_{name}.cos")
        r1, _ = _compile_stage1(src, tmp_path, stage1, name=f"s1_{name}.cos")
        assert r0.returncode == 1 and r1.returncode == 1, name
        assert (needle, line) in _diag(r0), (name, _diag(r0), r0.stderr)
        assert (needle, line) in _diag(r1), (name, _diag(r1), r1.stdout)

    # Valid strict program: stage0 and stage1 produce byte-identical -O0 output.
    valid = """#%strict = on
var G = 7
function add(a, b)
{
    let s = a + b
    return s
}
print(add(G, 5))
print(<{G}>)
"""
    r0, o0 = _compile_stage0(valid, tmp_path, name="valid0.cos")
    r1, o1 = _compile_stage1(valid, tmp_path, stage1, name="valid1.cos")
    assert r0.returncode == 0, r0.stderr
    assert r1.returncode == 0, r1.stdout
    assert o0.read_bytes() == o1.read_bytes()
    assert o0.read_bytes()[HEADER_FLAGS_OFF] == 1


# --------------------------------------------------------------------------
# Runtime strict checks (empty values) across interpreter / JIT / AOT
# --------------------------------------------------------------------------
RUNTIME_CASES = [
    ("store_local", """#%strict = on
function nothing()
{
    let q = 1
}
function demo()
{
    let p = nothing()
    return 0
}
print(demo())
""", "strict mode: cannot store an empty value"),
    ("store_global", """#%strict = on
function nothing()
{
    let q = 1
}
var g = nothing()
print(1)
""", "strict mode: cannot store an empty value"),
    ("print_none", """#%strict = on
function nothing()
{
    let q = 1
}
function demo()
{
    print(nothing())
    return 0
}
print(demo())
""", "strict mode: cannot print an empty value"),
    ("call_arg", """#%strict = on
function nothing()
{
    let q = 1
}
function take(v)
{
    return v
}
function demo()
{
    return take(nothing())
}
print(demo())
""", "strict mode: call argument is empty"),
    ("array_elem", """#%strict = on
function nothing()
{
    let q = 1
}
print(array_len([nothing(), 1]))
""", "strict mode: array element is empty"),
    ("record_field", """#%strict = on
record P { x, y }
function nothing()
{
    let q = 1
}
print(is_record(P(nothing(), 1)))
""", "strict mode: record field is empty"),
]


@pytest.mark.parametrize("case", RUNTIME_CASES, ids=[c[0] for c in RUNTIME_CASES])
def test_strict_runtime_rejections(case, tmp_path):
    name, src, needle = case
    for opt in (0, 2):
        for jit in (True, False):
            r = run_source(src, tmp_path=tmp_path, opt=opt, jit=jit, name=f"{name}.cos")
            assert r.returncode == 1, (name, opt, jit, r.stdout, r.stderr)
            assert needle in (r.stdout + r.stderr), (name, opt, jit, r.stdout, r.stderr)


def test_strict_runtime_old_bytecode_unchanged_and_override(tmp_path):
    # Without strict, the same program prints 0 (none passed around silently).
    plain = """function nothing()
{
    let q = 1
}
function demo()
{
    let p = nothing()
    return 0
}
print(demo())
"""
    r = run_source(plain, tmp_path=tmp_path, opt=0, name="plain_none.cos")
    assert r.returncode == 0 and r.stdout.strip() == "0"

    # Compiled without strict, executed with `cosmic run --strict`: runtime override.
    cbc = tmp_path / "plain_none.cbc"
    src = tmp_path / "plain_none.cos"
    r = run_cmd([str(COSMICC), "-O0", str(src), "-o", str(cbc)])
    assert r.returncode == 0, r.stderr
    assert cbc.read_bytes()[HEADER_FLAGS_OFF] == 0
    r = run_cmd([str(COSMIC), "run", "--no-cache", str(cbc)])
    assert r.returncode == 0 and r.stdout.strip() == "0"
    r = run_cmd([str(COSMIC), "run", "--strict", str(cbc)])
    assert r.returncode == 1 and "strict mode: cannot store an empty value" in r.stderr


def test_strict_runtime_uninitialized_local_and_soft_global(tmp_path):
    # Non-strict compiler accepts both programs; strict runtime rejects the empty values.
    uninit_src = """function f(flag)
{
    if (flag)
    {
        let x = 1
    }
    return x
}
print(f(0))
"""
    r = run_source(uninit_src, tmp_path=tmp_path, opt=0, name="uninit_rt.cos")
    assert r.returncode == 0
    src = tmp_path / "uninit_rt.cos"
    cbc = tmp_path / "uninit_rt.cbc"
    assert run_cmd([str(COSMICC), "-O0", str(src), "-o", str(cbc)]).returncode == 0
    r = run_cmd([str(COSMIC), "run", "--strict", str(cbc)])
    assert r.returncode == 1 and "strict mode: local variable is empty" in r.stderr

    soft_src = 'print (<{missing}>)\n'
    r = run_source(soft_src, tmp_path=tmp_path, opt=0, name="soft_rt.cos")
    assert r.returncode == 0
    src = tmp_path / "soft_rt.cos"
    cbc = tmp_path / "soft_rt.cbc"
    assert run_cmd([str(COSMICC), "-O0", str(src), "-o", str(cbc)]).returncode == 0
    r = run_cmd([str(COSMIC), "run", "--strict", str(cbc)])
    assert r.returncode == 1 and "strict mode: global variable 'missing' is not available" in r.stderr


def test_strict_runtime_aot_matches(tmp_path):
    if not sys.platform.startswith("win"):
        pytest.skip("x64 AOT executable is Windows-only in this build")
    src = """#%strict = on
function nothing()
{
    let q = 1
}
function demo()
{
    let p = nothing()
    return 0
}
print(demo())
"""
    p = tmp_path / "aot_rt.cos"
    p.write_text(src, encoding="utf-8")
    exe = tmp_path / "aot_rt.exe"
    r = run_cmd([str(COSMIC), "build", "--strict", "--x64", str(p), "-o", str(exe)], timeout=120)
    assert r.returncode == 0, r.stderr
    r = run_cmd([str(exe)])
    assert r.returncode == 1 and "strict mode: cannot store an empty value" in (r.stdout + r.stderr)
