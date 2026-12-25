"""v22.2 tests: Linux x86-64 AOT (`cosmic build --x64` -> ELF executable)."""

from __future__ import annotations

import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")

pytestmark = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="Linux ELF output only")

HELLO_SRC = """#% v22.2 ELF smoke test
function fib(n)
{
    let a = 0
    let b = 1
    let i = 0
    while (i < n)
    {
        let t = a + b
        set a = b
        set b = t
        set i = i + 1
    }
    return a
}
function main()
{
    let i = 0
    while (i < 10)
    {
        print(fib(i))
        set i = i + 1
    }
    print(text_concat("sum=", to_text(fib(20))))
}
main()
"""


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT)


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def out_lines(r) -> list[str]:
    return r.stdout.decode("utf-8", "replace").strip().splitlines()


def build_exe(tmp_path: Path, name: str, src_text: str) -> Path:
    src = tmp_path / f"{name}.cos"
    src.write_text(src_text, encoding="utf-8")
    exe = tmp_path / name
    r = run([COSMIC, "build", src, "--x64", "-O2", "-q", "-o", exe])
    assert r.returncode == 0, err_text(r)
    assert exe.is_file()
    return exe


def test_elf_header_and_execution(tmp_path):
    exe = build_exe(tmp_path, "hello", HELLO_SRC)
    data = exe.read_bytes()
    assert data[:4] == b"\x7fELF"
    assert data[4] == 2 and data[5] == 1  # ELFCLASS64, little-endian
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    assert (e_type, e_machine) == (2, 62)  # ET_EXEC, EM_X86_64
    e_entry = struct.unpack_from("<Q", data, 24)[0]
    assert e_entry >= 0x800000  # crt _start lives in the runtime image
    assert exe.stat().st_mode & 0o111  # executable bit is set

    ri = run([COSMIC, "run", tmp_path / "hello.cos", "--no-cache", "--no-jit"])
    assert ri.returncode == 0, err_text(ri)
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert out_lines(ra) == out_lines(ri)
    assert out_lines(ra) == ["0", "1", "1", "2", "3", "5", "8", "13", "21", "34", "sum=6765"]


def test_program_arguments_and_stdin_are_visible(tmp_path):
    src = """function main()
{
    print(args_count())
    let i = 0
    while (i < args_count())
    {
        print(args_at(i))
        set i = i + 1
    }
}
main()
"""
    exe = build_exe(tmp_path, "args", src)
    ra = subprocess.run([str(exe), "alpha", "beta"], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert out_lines(ra) == ["2", "alpha", "beta"]


def test_runtime_error_exits_nonzero(tmp_path):
    exe = build_exe(tmp_path, "boom", "print(1 / 0)\n")
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode != 0
    assert b"division by zero" in ra.stderr


def test_dll_build_is_rejected_on_linux(tmp_path):
    src = tmp_path / "x.cos"
    src.write_text(HELLO_SRC + "#export fib (INT) -> INT\n", encoding="utf-8")
    r = run([COSMIC, "build", src, "--dll", "-o", tmp_path / "x.dll"])
    assert r.returncode != 0
    assert "win-x64" in err_text(r)


def test_calldll_mixed_abi_with_shared_library(tmp_path):
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        pytest.skip("no C compiler to build the test shared library")
    csrc = tmp_path / "libfx.c"
    csrc.write_text(
        "#include <stdint.h>\n"
        "double mix4(int a, double b, int c, double d) { return a + b + c + d; }\n"
        "int64_t sum12(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f,"
        " int64_t g, int64_t h, int64_t i, int64_t j, int64_t k, int64_t l)"
        " { return a + b*2 + c*3 + d*4 + e*5 + f*6 + g*7 + h*8 + i*9 + j*10 + k*11 + l*12; }\n"
        "float fadd(float x, float y) { return x + y; }\n"
        "int32_t neg(int32_t x) { return -x; }\n",
        encoding="utf-8",
    )
    so = tmp_path / "libfx.so"
    r = subprocess.run([cc, "-shared", "-fPIC", "-O1", "-o", so, csrc], capture_output=True)
    if r.returncode != 0:
        pytest.skip("cannot build the test shared library")

    src = tmp_path / "caller.cos"
    src.write_text(
        "#dll\n"
        f"#extern mix4 (INT, DOUBLE, INT, DOUBLE) -> DOUBLE\n"
        f"#extern sum12 (INT, INT, INT, INT, INT, INT, INT, INT, INT, INT, INT, INT) -> INT\n"
        f"#extern fadd (FLOAT32, FLOAT32) -> FLOAT32\n"
        f"#extern neg (INT32) -> INT32\n"
        f"calldll = ({so})\n"
        f"cdll = come ({so}) (mix4) (1) (2.5) (3) (4.25)\n"
        f"if up = (ok) goto (push ({{r1}} = {{(in = up)}}))\n"
        f"cdll = come ({so}) (sum12) (1) (2) (3) (4) (5) (6) (7) (8) (9) (10) (11) (12)\n"
        f"if up = (ok) goto (push ({{r2}} = {{(in = up)}}))\n"
        f"cdll = come ({so}) (fadd) (1.5) (2.25)\n"
        f"if up = (ok) goto (push ({{r3}} = {{(in = up)}}))\n"
        f"cdll = come ({so}) (neg) (7)\n"
        f"if up = (ok) goto (push ({{r4}} = {{(in = up)}}))\n"
        "print(<{r1}>)\nprint(<{r2}>)\nprint(<{r3}>)\nprint(<{r4}>)\n"
        ,
        encoding="utf-8",
    )
    ri = run([COSMIC, "run", src, "--no-cache", "--no-jit"])
    assert ri.returncode == 0, err_text(ri)
    expected = out_lines(ri)
    assert expected == ["10.75", "650", "3.75", "-7"]

    exe = tmp_path / "caller"
    rb = run([COSMIC, "build", src, "--x64", "-q", "-o", exe])
    assert rb.returncode == 0, err_text(rb)
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert out_lines(ra) == expected
