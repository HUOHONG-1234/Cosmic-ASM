"""v23.4 (Marisa) tests: rewritten BigInt (2^64 limbs, Karatsuba, Knuth D,
fast base conversion, raised caps, product-tree factorial/comb)."""

from __future__ import annotations

import math
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_env = os.environ.get("COSMIC_NATIVE_DIR")
_BUILD = Path(_env) if _env else ROOT / "native" / "build"
COSMIC = _BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def run_src(tmp_path: Path, text: str, name: str = "prog.cos"):
    src = tmp_path / name
    src.write_text(text, encoding="utf-8")
    return subprocess.run([str(COSMIC), "run", src, "--no-cache"], capture_output=True, text=True, cwd=ROOT)


def out(r) -> str:
    return r.stdout


def err(r) -> str:
    return r.stderr


def test_bigint_ops_match_python(tmp_path: Path) -> None:
    try:
        sys.set_int_max_str_digits(0)
    except Exception:
        pass
    a = 123456789012345678901234567890123456789012345678901234567890
    b = -987654321098765432109876543210987654321
    exprs = [
        ("a + b", a + b),
        ("a - b", a - b),
        ("a * b", a * b),
        ("a // b", a // b),
        ("a % b", a % b),
        ("a & b", a & b),
        ("a | b", a | b),
        ("a ^ b", a ^ b),
        ("~a", ~a),
        ("a << 130", a << 130),
        ("a >> 77", a >> 77),
        ("b >> 77", b >> 77),
        ("b << 0", b << 0),
        ("pow(a, 3)", a ** 3),
        ("pow(-2, 101)", (-2) ** 101),
        ("to_number(to_text(a))", a),
        ("unhex(hex(a))", a),
        ("unhex(hex(b))", b),
    ]
    lines = ["#%math = bigint", "function f()", "{", f'    let a = to_number("{a}")', f'    let b = to_number("{b}")']
    for e, _ in exprs:
        lines.append(f"    print({e})")
    lines += ["    return 0", "}", "f()", ""]
    r = run_src(tmp_path, "\n".join(lines))
    assert r.returncode == 0, err(r)
    got = out(r).split()
    assert got == [str(v) for _, v in exprs]


def test_bigint_large_mul_and_divide_cross_thresholds(tmp_path: Path) -> None:
    """Sizes that cross the Karatsuba threshold (~32 limbs) and the squaring path."""
    try:
        sys.set_int_max_str_digits(0)
    except Exception:
        pass
    import random

    rnd = random.Random(20241228)
    exprs = []
    for digits in (10, 300, 700, 1300, 2600):
        x = rnd.randrange(10 ** (digits - 1), 10 ** digits)
        y = rnd.randrange(10 ** (digits // 2), 10 ** (digits // 2 + 1))
        exprs.append((x, y, x * y, x // y, x % y, x * x))
    lines = ["#%math = bigint", "function f()", "{"]
    expected = []
    for i, (x, y, m, q, r, sq) in enumerate(exprs):
        lines.append(f'    let x{i} = to_number("{x}")')
        lines.append(f'    let y{i} = to_number("{y}")')
        lines.append(f"    print(x{i} * y{i})")
        lines.append(f"    print(x{i} * x{i})")
        lines.append(f"    print(x{i} // y{i})")
        lines.append(f"    print(x{i} % y{i})")
        expected += [str(m), str(sq), str(q), str(r)]
    lines += ["    return 0", "}", "f()", ""]
    r = run_src(tmp_path, "\n".join(lines))
    assert r.returncode == 0, err(r)
    assert out(r).split() == expected


def test_bigint_caps_raised(tmp_path: Path) -> None:
    src = """#%math = bigint
function f()
{
    let p = pow(2, 1000000)
    print(strlen(hex(p)))
    print(strlen(to_text(pow(10, 20000))))
    let f20 = factorial(20000)
    print(strlen(to_text(f20)))
    let f200 = factorial(200)
    print(to_text(f200))
    print(comb(50, 25))
    print(perm(30, 10))
    print(strlen(to_text(comb(60000, 30000))))
    return 0
}
f()
"""
    r = run_src(tmp_path, src)
    assert r.returncode == 0, err(r)
    lines = out(r).splitlines()
    assert lines[0] == str(len(format(1 << 1000000, "x")))  # 250001 hex digits
    assert lines[1] == "20001"
    assert lines[2] == str(len(str(math.factorial(20000))))
    assert lines[3] == str(math.factorial(200))
    assert lines[4] == str(math.comb(50, 25))
    assert lines[5] == str(math.perm(30, 10))
    assert lines[6] == str(len(str(math.comb(60000, 30000))))


def test_bigint_caps_errors(tmp_path: Path) -> None:
    bad_pow = "#%math = bigint\nfunction f()\n{\n    print(pow(2, 1099511627776))\n    return 0\n}\nf()\n"
    r = run_src(tmp_path, bad_pow, "pow.cos")
    assert r.returncode != 0
    assert "too large" in err(r)
    bad_fact = "print(factorial(200001))\n"
    r = run_src(tmp_path, bad_fact, "fact.cos")
    assert r.returncode != 0
    assert "factorial argument too large" in err(r)
    bad_comb = "print(comb(200001, 5))\n"
    r = run_src(tmp_path, bad_comb, "comb.cos")
    assert r.returncode != 0
    assert "comb argument too large" in err(r)


def test_bigint_digits_constants(tmp_path: Path) -> None:
    src = """#%math = bigint
function f()
{
    print(pi_str(40))
    print(e_str(20))
    print(sqrt2_str(20))
    return 0
}
f()
"""
    r = run_src(tmp_path, src)
    assert r.returncode == 0, err(r)
    lines = out(r).splitlines()
    assert lines[0] == "3.1415926535897932384626433832795028841971"
    assert lines[1].startswith("2.71828182845904523536")
    assert lines[2].startswith("1.4142135623730950488")


def test_bigint_hex_and_text_large(tmp_path: Path) -> None:
    """A ~40000-digit value survives decimal & hex round-trips."""
    x = 10 ** 40000 + 123456789
    hx = format(x, "x")
    dig = str(x)
    src = f"""#%math = bigint
function f()
{{
    let a = unhex("{hx}")
    let b = to_number("{dig}")
    print(a == b)
    print(to_text(a) == "{dig}")
    print(hex(a) == "{hx}")
    return 0
}}
f()
"""
    r = run_src(tmp_path, src)
    assert r.returncode == 0, err(r)
    assert out(r).split() == ["1", "1", "1"]

