"""v21 tests: PHP-style tolerant mode (warnings + fallback values)."""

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


def run_src(src: Path, *args: str):
    return run([COSMIC, "run", src, "--no-cache", *args])


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


TOL_BASIC = """#%tolerant = on
function f()
{
    let a = 1 / 0
    print(a)
    let b = 0 / 0
    print(b)
    let c = 7 // 0
    print(is_none(c))
    let d = 7 % 0
    print(is_none(d))
    return warnings_count()
}
print(f())
"""


def test_tolerant_division_fallbacks(tmp_path):
    src = write_src(tmp_path, TOL_BASIC)
    r = run_src(src, "--no-jit")
    assert r.returncode == 0, err_text(r)
    assert out_text(r).split() == ["inf", "nan", "1", "1", "4"]
    err = err_text(r)
    assert err.count("warning:") == 4
    assert "division by zero" in err
    assert "error:" not in err

    # Without opt-in the same program is a hard error.
    plain = write_src(tmp_path, TOL_BASIC.replace("#%tolerant = on\n", ""), "plain.cos")
    rp = run_src(plain, "--no-jit")
    assert rp.returncode == 1
    assert "division by zero" in err_text(rp)


def test_tolerant_array_global_and_coercion(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
function f()
{
    let a = [10, 20, 30]
    print(a[1])
    print(is_none(a[9]))
    print(is_none(a[-1]))
    print(is_none(a[1.5]))
    let q = 5
    print(is_none(q[0]))
    set q[0] = 1
    set a[9] = 7
    set a[1.5] = 7
    print(a[1])
    print(is_none(missing_global))
    print(missing_global2 + 2)
    let t = "not-a-number"
    print(t * 2)
    let arr = [1, 2]
    print(arr + 1)
    return warnings_count()
}
print(f())
""")
    r = run_src(src, "--no-jit")
    assert r.returncode == 0, err_text(r)
    # a[9]/a[-1]/a[1.5] reads, q[0] read/write, a[9]/a[1.5] writes,
    # missing_global, missing_global2, text coercion, array coercion.
    assert out_text(r).split() == ["20", "1", "1", "1", "1", "20", "1", "2", "0", "1", "11"]
    assert err_text(r).count("warning:") == 11
    assert "array index out of range" in err_text(r)
    assert "variable 'missing_global' is not available" in err_text(r)


def test_tolerant_builtin_argument_errors(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
function f()
{
    print(is_none(abs("abc")))
    print(is_none(array_at([1, 2], 9)))
    print(is_none(type_of()))
    print(is_none(hex_decode("zz")))
    return warnings_count()
}
print(f())
""")
    r = run_src(src, "--no-jit")
    assert r.returncode == 0, err_text(r)
    assert out_text(r).split() == ["1", "1", "1", "1", "4"]
    err = err_text(r)
    assert "abs expects numeric arguments" in err
    assert "array_at index out of range" in err
    assert "type_of expects 1 argument" in err
    assert "invalid hexadecimal input" in err

    plain = write_src(tmp_path, src.read_text(encoding="utf-8").replace("#%tolerant = on\n", ""), "plain.cos")
    rp = run_src(plain, "--no-jit")
    assert rp.returncode == 1
    assert "abs expects numeric arguments" in err_text(rp)


def test_tolerant_php_alias_and_cli_override(tmp_path):
    src_off = write_src(tmp_path, TOL_BASIC.replace("#%tolerant = on", "#%tolerant = off"), "off.cos")
    r0 = run_src(src_off, "--no-jit")
    assert r0.returncode == 1

    r1 = run_src(src_off, "--no-jit", "--tolerant")
    assert r1.returncode == 0, err_text(r1)
    assert out_text(r1).split() == ["inf", "nan", "1", "1", "4"]

    r2 = run_src(src_off, "--no-jit", "--tolerant", "--no-warnings")
    assert r2.returncode == 0, err_text(r2)
    assert out_text(r2).split() == ["inf", "nan", "1", "1", "4"]
    assert err_text(r2) == ""

    php = write_src(tmp_path, TOL_BASIC.replace("#%tolerant = on", "#%tolerant = php"), "php.cos")
    r3 = run_src(php, "--no-jit", "--no-warnings")
    assert r3.returncode == 0
    assert out_text(r3).split() == ["inf", "nan", "1", "1", "4"]


def test_tolerant_strict_mutual_exclusion(tmp_path):
    src = write_src(tmp_path, "#%strict = on\n#%tolerant = on\nfunction f()\n{\n    return 1\n}\nprint(f())\n")
    r = run_src(src)
    assert r.returncode == 1
    assert "strict and tolerant are mutually exclusive" in err_text(r)

    src2 = write_src(tmp_path, "function f()\n{\n    return 1\n}\nprint(f())\n", "ok.cos")
    r2 = run_src(src2, "--strict", "--tolerant")
    assert r2.returncode == 1
    assert "strict and tolerant are mutually exclusive" in err_text(r2)

    rc = run([COSMICC, "--strict", "--tolerant", src2, "--check"])
    assert rc.returncode == 1
    assert "strict and tolerant are mutually exclusive" in err_text(rc)

    # Header flags vs CLI runtime overrides must also be mutually exclusive.
    strict_src = write_src(
        tmp_path,
        "#%strict = on\nfunction f()\n{\n    return 1\n}\nprint(f())\n",
        "strict.cos",
    )
    strict_cbc = tmp_path / "strict.cbc"
    rb = run([COSMIC, "build", strict_src, "-o", strict_cbc, "-q"])
    assert rb.returncode == 0, err_text(rb)
    r3 = run([COSMIC, "run", strict_cbc, "--no-jit", "--tolerant"])
    assert r3.returncode == 1
    assert "strict and tolerant are mutually exclusive" in err_text(r3)

    tol_src = write_src(
        tmp_path,
        "#%tolerant = on\nfunction f()\n{\n    return 1\n}\nprint(f())\n",
        "tolhdr.cos",
    )
    tol_cbc = tmp_path / "tolhdr.cbc"
    rb2 = run([COSMIC, "build", tol_src, "-o", tol_cbc, "-q"])
    assert rb2.returncode == 0, err_text(rb2)
    r4 = run([COSMIC, "run", tol_cbc, "--no-jit", "--strict"])
    assert r4.returncode == 1
    assert "strict and tolerant are mutually exclusive" in err_text(r4)


def test_tolerant_warnings_api_and_cap(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
function f()
{
    let i = 0
    while (i < 1030)
    {
        let x = 1 / 0
        set i = i + 1
    }
    print(warnings_count())
    print(warnings_get(0))
    print(warnings_last())
    print(is_none(warnings_get(5000)))
    let before = warnings_count()
    warnings_clear()
    print(before)
    print(warnings_count())
    return 0
}
f()
""")
    r = run_src(src, "--no-jit", "--no-warnings")
    assert r.returncode == 0, err_text(r)
    lines = out_text(r).splitlines()
    assert lines[0] == "1024"
    assert "division by zero" in lines[1]
    assert "division by zero" in lines[2]
    assert lines[3] == "1"
    assert lines[4] == "1024"
    assert lines[5] == "0"
    assert err_text(r) == ""


def test_tolerant_float64_loop_jit_deopt(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
function f(n)
{
    let s = 0.0
    let i = 0
    while (i < n)
    {
        set s = s + 1.0 / 0.0
        set i = i + 1
    }
    return warnings_count()
}
print(f(5))
""")
    r_no = run_src(src, "--no-jit")
    r_jit = run_src(src, "--jit-threshold", "1")
    assert r_no.returncode == 0, err_text(r_no)
    assert r_jit.returncode == 0, err_text(r_jit)
    assert out_text(r_no).split() == ["5"]
    assert out_text(r_jit).split() == ["5"]
    assert err_text(r_jit) == err_text(r_no)
    assert err_text(r_no).count("warning:") == 5


def test_tolerant_warning_does_not_trigger_catch(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
try
{
    print(1 / 0)
}
catch
{
    print("caught")
}
print(warnings_count())
""")
    r = run_src(src, "--no-jit")
    assert r.returncode == 0, err_text(r)
    assert out_text(r).split() == ["inf", "1"]


def test_tolerant_hard_errors_still_fail(tmp_path):
    recursive = write_src(tmp_path, """#%tolerant = on
function f(n)
{
    return f(n + 1)
}
print(f(0))
""")
    r = run_src(recursive)
    assert r.returncode == 1
    assert "recursion depth" in err_text(r)

    unknown = write_src(tmp_path, """#%tolerant = on
function f()
{
    return no_such_function()
}
print(f())
""", "unknown.cos")
    r2 = run_src(unknown)
    assert r2.returncode == 1
    assert "unknown function" in err_text(r2)


def test_tolerant_array_global_builtin_backends(tmp_path):
    src = write_src(tmp_path, """#%tolerant = on
function f()
{
    let arr = [1, 2, 3]
    print(is_none(arr[9]))
    print(is_none(missing_global))
    print(is_none(abs("x")))
    let q = 5
    print(is_none(q[0]))
    set arr[7] = 99
    print(arr[0])
    return warnings_count()
}
print(f())
""")
    r_no = run_src(src, "--no-jit")
    r_jit = run_src(src, "--jit-threshold", "1")
    assert r_no.returncode == 0, err_text(r_no)
    assert r_jit.returncode == 0, err_text(r_jit)
    want_out = out_text(r_no)
    assert want_out.split() == ["1", "1", "1", "1", "1", "5"]
    assert out_text(r_jit) == want_out
    assert err_text(r_jit) == err_text(r_no)
    assert err_text(r_no).count("warning:") == 5

    exe = tmp_path / ("tolarr.exe" if sys.platform == "win32" else "tolarr")
    b = run([COSMIC, "build", src, "--x64", "-q", "-o", exe])
    assert b.returncode == 0, err_text(b)
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert out_text(ra) == want_out
    assert err_text(ra) == err_text(r_no)


def test_tolerant_pyint_combo_and_backends(tmp_path):
    src = write_src(tmp_path, """#%math = int
#%tolerant = on
function f(n)
{
    let huge = 2 ** 100
    print(huge)
    let s = 0
    let i = 0
    while (i < n)
    {
        set s = s + 1 / 0
        set i = i + 1
    }
    print(s)
    let x = 1 // 0
    print(is_none(x))
    return warnings_count()
}
print(f(3))
""")
    r_no = run_src(src, "--no-jit")
    r_jit = run_src(src, "--jit-threshold", "1")
    assert r_no.returncode == 0, err_text(r_no)
    assert r_jit.returncode == 0, err_text(r_jit)
    want_out = out_text(r_no)
    assert want_out.split() == ["1267650600228229401496703205376", "inf", "1", "4"]
    assert out_text(r_jit) == want_out
    assert err_text(r_no) == err_text(r_jit)
    assert err_text(r_no).count("warning:") == 4

    exe = tmp_path / ("tol.exe" if sys.platform == "win32" else "tol")
    b = run([COSMIC, "build", src, "--x64", "-q", "-o", exe])
    assert b.returncode == 0, err_text(b)
    ra = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert ra.returncode == 0, err_text(ra)
    assert out_text(ra) == want_out
    assert err_text(ra) == err_text(r_no)
