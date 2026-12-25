"""v22.2 tests: `#export` + `cosmic build --dll` produces loadable win-x64 DLLs."""

from __future__ import annotations

import ctypes
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="DLL output is win-x64 only")

DLL_SRC = """#% v22.2 DLL fixture
function add(a, b)
{
    return a + b
}
function scale(x)
{
    return x * 2.5
}
function sq32(x)
{
    return x * x
}
function greet(name)
{
    return text_concat("hello ", name)
}
function many(a, b, c, d, f, g)
{
    return a + b * 2 + c * 3 + d * 4 + f * 5 + g * 6
}
function mix(a, b, c, d)
{
    return a + b + c + d
}
function boom(x)
{
    return x / 0
}
#export add (INT, INT) -> INT
#export scale (DOUBLE) -> DOUBLE as dll_scale
#export sq32 (INT32) -> INT32
#export greet (STR) -> STR
#export many (INT, INT, INT, INT, INT, INT) -> INT
#export mix (INT, DOUBLE, INT, DOUBLE) -> DOUBLE as dll_mix
#export boom (INT) -> INT
"""


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT)


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def build_dll(tmp_path: Path, name: str = "dllfx", src_text: str = DLL_SRC) -> Path:
    src = tmp_path / f"{name}.cos"
    src.write_text(src_text, encoding="utf-8")
    out = tmp_path / f"{name}.dll"
    r = run([COSMIC, "build", src, "--dll", "-q", "-o", out])
    assert r.returncode == 0, err_text(r)
    assert out.exists()
    return out


def load(path: Path):
    dll = ctypes.CDLL(str(path))
    dll.cosmic_dll_last_error.restype = ctypes.c_char_p
    return dll


@pytest.fixture(scope="module")
def built(tmp_path_factory):
    return build_dll(tmp_path_factory.mktemp("v22dll"))


def test_scalar_exports(built):
    dll = load(built)
    dll.add.argtypes = [ctypes.c_int64, ctypes.c_int64]
    dll.add.restype = ctypes.c_int64
    dll.dll_scale.argtypes = [ctypes.c_double]
    dll.dll_scale.restype = ctypes.c_double
    dll.sq32.argtypes = [ctypes.c_int32]
    dll.sq32.restype = ctypes.c_int32

    assert dll.add(2, 3) == 5
    assert dll.add(-10, 4) == -6
    assert dll.dll_scale(4.0) == 10.0
    assert dll.sq32(-7) == 49
    # repeated calls reuse the module's single VM
    for i in range(1000):
        assert dll.add(i, 1) == i + 1
    assert dll.cosmic_dll_last_error() is None


def test_string_export(built):
    dll = load(built)
    dll.greet.argtypes = [ctypes.c_char_p]
    dll.greet.restype = ctypes.c_char_p
    assert dll.greet(b"cosmic") == b"hello cosmic"
    assert dll.greet(b"world") == b"hello world"


def test_many_arguments_across_stack_slots(built):
    dll = load(built)
    dll.many.argtypes = [ctypes.c_int64] * 6
    dll.many.restype = ctypes.c_int64
    assert dll.many(1, 2, 3, 4, 5, 6) == 1 + 4 + 9 + 16 + 25 + 36


def test_mixed_int_and_double_registers(built):
    dll = load(built)
    dll.dll_mix.argtypes = [ctypes.c_int64, ctypes.c_double, ctypes.c_int64, ctypes.c_double]
    dll.dll_mix.restype = ctypes.c_double
    assert dll.dll_mix(1, 2.5, 3, 4.25) == 10.75


def test_runtime_error_is_reported_not_fatal(built):
    dll = load(built)
    dll.boom.argtypes = [ctypes.c_int64]
    dll.boom.restype = ctypes.c_int64
    dll.add.argtypes = [ctypes.c_int64, ctypes.c_int64]
    dll.add.restype = ctypes.c_int64

    assert dll.boom(3) == 0
    msg = dll.cosmic_dll_last_error()
    assert msg is not None and b"division by zero" in msg
    # the cleared error does not poison later calls
    assert dll.add(1, 2) == 3
    assert dll.cosmic_dll_last_error() is None


def test_two_modules_load_at_independent_bases(tmp_path):
    a = build_dll(tmp_path, "dll_a")
    b = build_dll(tmp_path, "dll_b")
    da, db = load(a), load(b)
    for dll in (da, db):
        dll.add.argtypes = [ctypes.c_int64, ctypes.c_int64]
        dll.add.restype = ctypes.c_int64
    assert da.add(20, 22) == 42
    assert db.add(1, 1) == 2
    assert da.add(3, 4) == 7


def test_default_output_name(tmp_path):
    src = tmp_path / "named.cos"
    src.write_text(DLL_SRC, encoding="utf-8")
    r = run([COSMIC, "build", src, "--dll"])
    assert r.returncode == 0, err_text(r)
    assert (tmp_path / "named.cos.dll").exists()


CALLER_SRC = """#% v22.2: call a Cosmic-built DLL through #extern / calldll
#dll
#extern add (INT, INT) -> INT
#extern scale (DOUBLE) -> DOUBLE as dll_scale
#extern mix (INT, DOUBLE, INT, DOUBLE) -> DOUBLE as dll_mix
#extern many (INT, INT, INT, INT, INT, INT) -> INT
calldll = ({dll})
cdll = come ({dll}) (add) (20) (22)
if up = (ok) goto (push ({{r1}} = {{(in = up)}}))
cdll = come ({dll}) (scale) (4.0)
if up = (ok) goto (push ({{r2}} = {{(in = up)}}))
cdll = come ({dll}) (mix) (1) (2.5) (3) (4.25)
if up = (ok) goto (push ({{r3}} = {{(in = up)}}))
cdll = come ({dll}) (many) (1) (2) (3) (4) (5) (6)
if up = (ok) goto (push ({{r4}} = {{(in = up)}}))
print (<{{r1}}>)
print (<{{r2}}>)
print (<{{r3}}>)
print (<{{r4}}>)
"""


def test_calldll_mixed_abi_roundtrip(built, tmp_path):
    """A Cosmic-produced DLL is itself a valid calldll target."""
    src = tmp_path / "caller.cos"
    src.write_text(CALLER_SRC.format(dll=built), encoding="utf-8")
    ri = run([COSMIC, "run", src, "--no-cache", "--no-jit"])
    assert ri.returncode == 0, err_text(ri)
    lines = ri.stdout.decode("utf-8", "replace").strip().splitlines()
    assert lines == ["42", "10", "10.75", "91"], lines

    exe = tmp_path / "caller.exe"
    rb = run([COSMIC, "build", src, "--x64", "-q", "-o", exe])
    assert rb.returncode == 0, err_text(rb)
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert ra.stdout.decode("utf-8", "replace").strip().splitlines() == lines


def test_rejects_bytecode_input_and_missing_exports(tmp_path):
    src = tmp_path / "plain.cos"
    src.write_text("print(1)\n", encoding="utf-8")
    cbc = tmp_path / "plain.cbc"
    r = run([COSMIC, "build", src, "-o", cbc])
    assert r.returncode == 0, err_text(r)
    r = run([COSMIC, "build", cbc, "--dll", "-o", tmp_path / "x.dll"])
    assert r.returncode != 0 and "--dll" in err_text(r)
    r = run([COSMIC, "build", src, "--dll", "-o", tmp_path / "y.dll"])
    assert r.returncode != 0 and "#export" in err_text(r)


@pytest.mark.parametrize(
    "decl, needle",
    [
        ("#export missing (INT) -> INT", "unknown function"),
        ("#export add (INT) -> INT", "argument"),
        ("#export add (FROB, INT) -> INT", "type"),
        ("#export add (INT, INT) -> VOID", None),  # void return is allowed
        ("#export add (INT, INT) -> INT\n#export add (INT, INT) -> INT", "duplicate"),
    ],
)
def test_export_validation(tmp_path, decl, needle):
    src = tmp_path / "bad.cos"
    src.write_text(
        "function add(a, b)\n{\n    return a + b\n}\n" + decl + "\n", encoding="utf-8"
    )
    r = run([COSMIC, "build", src, "--dll", "-o", tmp_path / "bad.dll"])
    if needle is None:
        assert r.returncode == 0, err_text(r)
    else:
        assert r.returncode != 0
        assert needle in err_text(r)
