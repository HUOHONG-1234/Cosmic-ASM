"""v21 tests: Python-style arbitrary-precision integers (#%math = int/pyint)."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")


def run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def write_src(tmp_path: Path, text: str, name: str = "prog.cos") -> Path:
    src = tmp_path / name
    src.write_text(text, encoding="utf-8")
    return src


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def run_src(src: Path, *args: str):
    return run([COSMIC, "run", src, "--no-cache", *args])


def run_three_backends(tmp_path: Path, src: Path):
    r_no = run_src(src, "--no-jit")
    r_jit = run_src(src, "--jit-threshold", "1")
    assert r_no.returncode == 0, err_text(r_no)
    assert r_jit.returncode == 0, err_text(r_jit)
    exe = tmp_path / ("prog.exe" if sys.platform == "win32" else "prog")
    b = run([COSMIC, "build", src, "--x64", "-q", "-o", exe])
    assert b.returncode == 0, err_text(b)
    r_aot = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert r_aot.returncode == 0, err_text(r_aot)
    assert out_text(r_jit) == out_text(r_no)
    assert out_text(r_aot) == out_text(r_no)
    return r_no, out_text(r_no)


def program_with_exprs(exprs: list[str], header: str = "#%math = int") -> str:
    lines = [header, "function f()", "{"]
    for e in exprs:
        lines.append(f"    print({e})")
    lines += ["    return 0", "}", "f()", ""]
    return "\n".join(lines)


def test_pyint_overflow_pow_and_division(tmp_path):
    exprs = [
        "9223372036854775807 + 1",
        "0 - 9223372036854775807 - 2",
        "2 ** 100",
        "2 ** 100 + 1",
        "1 / 2",
        "2 ** -1",
        "0 ** 0",
        "0 - 9223372036854775807 - 1",
    ]
    expected = [str(eval(e)) for e in exprs]
    factorial_expr = (
        "function fact()\n{\n    let d = 1\n    let i = 1\n"
        "    while (i <= 30)\n    {\n        set d = d * i\n        set i = i + 1\n    }\n"
        "    return d\n}\n"
    )
    src_text = (
        "#%math = int\n"
        + factorial_expr
        + "function f()\n{\n"
        + "".join(f"    print({e})\n" for e in exprs)
        + "    print(fact())\n"
        + "    return 0\n}\nf()\n"
    )
    src = write_src(tmp_path, src_text)
    r, out = run_three_backends(tmp_path, src)
    import math
    assert out.split() == expected + [str(math.factorial(30))]

    # #%math = pyint is an alias.
    pyint_src = write_src(tmp_path, src_text.replace("#%math = int", "#%math = pyint"), "pyint.cos")
    r2 = run_src(pyint_src, "--no-jit")
    assert r2.returncode == 0, err_text(r2)
    assert out_text(r2) == out


def test_pyint_negative_floor_mod(tmp_path):
    pairs = [
        ("7", "3"),
        ("0 - 7", "3"),
        ("7", "0 - 3"),
        ("0 - 7", "0 - 3"),
        ("2 ** 100 + 7", "3"),
        ("0 - (2 ** 100 + 7)", "3"),
        ("2 ** 100 + 7", "0 - 3"),
        ("0 - (2 ** 100 + 7)", "0 - 3"),
    ]
    exprs = []
    expected = []
    for a, b in pairs:
        exprs.append(f"({a}) // ({b})")
        expected.append(str(eval(exprs[-1])))
        exprs.append(f"({a}) % ({b})")
        expected.append(str(eval(exprs[-1])))
    src = write_src(tmp_path, program_with_exprs(exprs))
    r, out = run_three_backends(tmp_path, src)
    assert out.split() == expected


def test_pyint_bitwise_shift_not(tmp_path):
    exprs = [
        "~5",
        "~(0 - 5)",
        "1 << 100",
        "(1 << 100) | 12345",
        "(2 ** 100 + 12345) & (2 ** 100 + 54321)",
        "(2 ** 100 + 12345) ^ (2 ** 100 + 54321)",
        "(0 - (1 << 100)) >> 5",
        "(0 - 5) >> 1",
        "(0 - 5) ^ 3",
        "(1 << 100) >> 99",
        "(1 << 100) >> 200",
        "(0 - (1 << 100)) >> 200",
        "~(1 << 100)",
        "((1 << 70) | (1 << 65)) & ~(1 << 65)",
    ]
    expected = [str(eval(e)) for e in exprs]
    src = write_src(tmp_path, program_with_exprs(exprs))
    r, out = run_three_backends(tmp_path, src)
    assert out.split() == expected


def test_pyint_mixed_float_comparisons(tmp_path):
    exprs = [
        "(2 ** 53 + 1) == 9007199254740992.0",
        "(2 ** 53 + 1) > 9007199254740992.0",
        "(2 ** 100) == 1267650600228229401496703205376.0",
        "(2 ** 100 + 1) == 1267650600228229401496703205376.0",
        "(2 ** 100 + 1) > 1267650600228229401496703205376.0",
        "(0 - (2 ** 100) - 1) < (0 - 1267650600228229401496703205376.0)",
        "(2 ** 100) > (2 ** 99)",
        "(0 - (2 ** 100)) < (0 - (2 ** 99))",
    ]
    expected = [str(int(eval(e))) for e in exprs]
    src = write_src(tmp_path, program_with_exprs(exprs))
    r, out = run_three_backends(tmp_path, src)
    assert out.split() == expected


def test_pyint_types_conversions_and_builtins(tmp_path):
    src = write_src(tmp_path, """#%math = int
function f()
{
    print(type_of(2 ** 100))
    print(is_int(2 ** 100))
    print(is_bigint(2 ** 100))
    print(type_of(2 ** 10))
    print(is_bigint(2 ** 10))
    print(to_number("1267650600228229401496703205376") == 2 ** 100)
    print(type_of(to_number("1267650600228229401496703205376")))
    print(pow(2, 100) == 2 ** 100)
    print(pow(2, -1))
    print(pow(0 - 2, 3))
    print(abs(0 - 9223372036854775807 - 1))
    print(hex(2 ** 100))
    print(unhex(hex(2 ** 100)) == 2 ** 100)
    print(json_encode(2 ** 100))
    print(json_decode(json_encode(2 ** 100)) == 2 ** 100)
    print(type_of(json_decode(json_encode(2 ** 100))))
    print(json_decode("[1267650600228229401496703205376]"))
    print(to_text(2 ** 100))
    let a = [2 ** 100 + 1]
    print(type_of(a[0]))
    print(a[0] == 2 ** 100 + 1)
    return 0
}
f()
""")
    r, out = run_three_backends(tmp_path, src)
    big = "1267650600228229401496703205376"
    assert out.split() == [
        "int", "1", "0", "int", "0", "1", "int", "1", "0.5", "-8",
        "9223372036854775808", format(2 ** 100, "x"), "1", big, "1", "int",
        f"[{big}]", big, "float", "0",
    ]


def test_pyint_literal_and_math_run_suffixes(tmp_path):
    src = write_src(tmp_path, """#%math = int
math_run 2 ** 100 = ? -int
if up = (ok) goto (push ({r} = {(in = up)}))
print (<{r}>)
math_run 7 // 2 = ? -pyint
if up = (ok) goto (push ({q} = {(in = up)}))
print (<{q}>)
math_run 1267650600228229401496703205376 + 1 = ? -int
if up = (ok) goto (push ({lit} = {(in = up)}))
print (<{lit}>)
""")
    r = run_src(src, "--no-jit")
    assert r.returncode == 0, err_text(r)
    assert out_text(r).split() == [
        "1267650600228229401496703205376", "3", "1267650600228229401496703205377",
    ]


def test_pyint_three_backend_loop_consistency(tmp_path):
    src = write_src(tmp_path, """#%math = int
function f(n)
{
    let s = 2 ** 100
    let i = 0
    while (i < n)
    {
        set s = (s + i * 1234567890123456789) ^ (s >> 3)
        set i = i + 1
    }
    print(s)
    print(s % 97)
    print(s // 12345678901234567)
    print(type_of(s))
    return 0
}
f(5)
""")
    r, out = run_three_backends(tmp_path, src)
    vals = out.split()
    assert len(vals) == 4 and vals[3] == "int"
    # Independently verify the same computation in Python.
    s = 2 ** 100
    for i in range(5):
        s = ((s + i * 1234567890123456789) ^ (s >> 3))
    assert vals[:3] == [str(s), str(s % 97), str(s // 12345678901234567)]


def test_pyint_error_paths(tmp_path):
    div0 = write_src(tmp_path, "#%math = int\nfunction f()\n{\n    return 1 / 0\n}\nprint(f())\n")
    r = run_src(div0, "--no-jit")
    assert r.returncode == 1
    assert "division by zero" in err_text(r)

    neg_shift = write_src(
        tmp_path, "#%math = int\nfunction f()\n{\n    return 1 << (0 - 1)\n}\nprint(f())\n", "shift.cos"
    )
    r2 = run_src(neg_shift, "--no-jit")
    assert r2.returncode == 1
    assert "shift count out of range" in err_text(r2)

    zero_neg_pow = write_src(
        tmp_path, "#%math = int\nfunction f()\n{\n    return 0 ** -1\n}\nprint(f())\n", "pow.cos"
    )
    r3 = run_src(zero_neg_pow, "--no-jit")
    assert r3.returncode == 1
    assert "division by zero" in err_text(r3)

    # 1/2 is true division (0.5), while int+int stays exact.
    half = write_src(
        tmp_path,
        "#%math = int\nfunction f()\n{\n    print(1 / 2)\n"
        "    return 7 // 2\n}\nprint(f())\n",
        "half.cos",
    )
    r4 = run_src(half, "--no-jit")
    assert r4.returncode == 0, err_text(r4)
    assert out_text(r4).split() == ["0.5", "3"]
