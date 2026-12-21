"""v14 (T5): native language semantics golden tests (migrated from the old
interpreter/compiler unittest suites; expectations are native v13 behaviour).

Every case is executed through ``cosmic run`` at -O0 and -O2 and must produce
identical stdout and exit code.
"""

from __future__ import annotations

from native_support import check_opt


def _run(source: str, tmp_path, expected: str) -> None:
    r = check_opt(source, tmp_path=tmp_path)
    assert r.returncode == 0, r.stderr
    assert r.stdout.replace("\r\n", "\n") == expected


def test_print_literal_and_concatenation(tmp_path):
    _run(
        'push ({a} = {"cos"})\npush ({b} = {a} (and) {"mos"})\n'
        'print (<{b}>)\nprint (<{"lone"}>)\n',
        tmp_path, "cosmos\nlone\n")


def test_variables_and_arithmetic_precedence(tmp_path):
    _run("print(2 + 3 * 4)\nprint((2 + 3) * 4)\nprint(10 - 3 - 2)\n",
         tmp_path, "14\n20\n5\n")


def test_math_modes_floor_and_wrap(tmp_path):
    _run("#%math = int64\nprint(-7 // 2)\nprint(-7 % 2)\nprint(7 // -2)\nprint(7 % -2)\n",
         tmp_path, "-4\n1\n-4\n-1\n")
    _run("#%math = uint32\nmath_run 0 - 1 = ? -uint32\nif up = (ok) goto (push ({w} = {(in = up)}))\n"
         "print (<{w}>)\nmath_run (0 - 1) >> 1 = ? -uint32\nif up = (ok) goto (push ({s} = {(in = up)}))\nprint (<{s}>)\n",
         tmp_path, "4294967295\n2147483647\n")
    _run("#%math = float64\nprint(7 / 2)\nprint(1 / 4)\n", tmp_path, "3.5\n0.25\n")
    _run("#%math = int64\nprint(2 ** 10)\nprint(~5)\nprint(not 0)\nprint(not 7)\n",
         tmp_path, "1024\n-6\n1\n0\n")


def test_bigint_and_complex(tmp_path):
    src = 'math_run 2 ** 100 = ? -bigint\nif up = (ok) goto (push ({huge} = {(in = up)}))\nprint (<{huge}>)\n'
    _run(src, tmp_path, str(2 ** 100) + "\n")
    src = ('math_run complex(1, 2) * complex(3, 4) = ? -complex\n'
           'if up = (ok) goto (push ({p} = {(in = up)}))\nprint (<{p}>)\n')
    _run(src, tmp_path, "-5+10i\n")


def test_loops_break_continue(tmp_path):
    src = """function sum_odds(limit)
{
    let total = 0
    let i = 0
    while (i < limit)
    {
        set i = i + 1
        if (i % 2 == 0)
        {
            continue
        }
        if (i > 9)
        {
            break
        }
        set total = total + i
    }
    return total
}
print(sum_odds(100))
"""
    _run(src, tmp_path, "25\n")


def test_if_else_and_return_paths(tmp_path):
    src = """function pick(score)
{
    if (score >= 90)
    {
        return 3
    }
    else
    {
        if (score >= 60)
        {
            return 2
        }
        else
        {
            return 1
        }
    }
}
print(pick(95))
print(pick(75))
print(pick(10))
"""
    _run(src, tmp_path, "3\n2\n1\n")


def test_recursion_and_closures(tmp_path):
    src = """function fact(n) = choose(n <= 1, 1, n * fact(n - 1))
function closure_demo(seed)
{
    let factor = 2
    function apply(value) = value * factor + seed
    let first = apply(3)
    set factor = 10
    let second = apply(3)
    return first * 100 + second
}
print(fact(10))
print(closure_demo(5))
"""
    # nested functions share the parent's upvalue slot: after set factor = 10,
    # second = 3*10+5 = 35; 11*100+35 = 1135 (native v13 semantics)
    _run(src, tmp_path, "3628800\n1135\n")


def test_records_and_operators(tmp_path):
    src = """record Point { x, y }
operator + Point = { left.x + right.x, left.y + right.y }
operator - Point = { left.x - right.x, left.y - right.y }
function record_demo()
{
    let base = Point(1, 2)
    let delta = Point(10, 20)
    let sum = base + delta
    let diff = delta - base
    let copy = sum
    set copy.x = 100
    return sum.x * 1000 + copy.x * 100 + diff.y
}
print(record_demo())
"""
    _run(src, tmp_path, "21018\n")


def test_record_text_fields(tmp_path):
    src = """record Token { kind : text, text : text, line }
function demo()
{
    let t = Token("ident", "cosmic", 3)
    return text_concat(text_concat(t.kind, ":"), t.text)
}
print(demo())
"""
    _run(src, tmp_path, "ident:cosmic\n")


def test_arrays_and_matrix_functions(tmp_path):
    src = """function total(values : array) = array_sum(values)
function demo()
{
    let a = array_fill(3, 7)
    set a = array_set(a, 1, 5)
    return total(a)
}
print(demo())
print(array_sum([1, 2, 3, 4]))
"""
    _run(src, tmp_path, "19\n10\n")


def test_text_and_bytes_functions(tmp_path):
    src = """function demo()
{
    let s = text_concat(upper("abc"), lower("DEF"))
    let b = bytes_from_str("hi")
    return text_concat(s, text_concat(":", str_from_bytes(b)))
}
print(demo())
print(strlen("abcdef"))
print(substr_bytes("宇宙", 0, 3))
"""
    _run(src, tmp_path, "ABCdef:hi\n6\n宇\n")


def test_nested_loops_and_scope(tmp_path):
    src = """function demo()
{
    let total = 0
    let i = 0
    while (i < 4)
    {
        let j = 0
        while (j < 3)
        {
            set total = total + i * j
            set j = j + 1
        }
        set i = i + 1
    }
    return total
}
print(demo())
"""
    _run(src, tmp_path, "18\n")


def test_exit_code(tmp_path):
    r = check_opt("print(1)\nexit(3)\nprint(2)\n", tmp_path=tmp_path)
    assert r.returncode == 3
    assert r.stdout.strip() == "1"


def test_program_arguments(tmp_path):
    src = ("function show()\n{\n    print(args_count())\n    let i = 0\n"
           "    while (i < args_count())\n    {\n        print(args_at(i))\n        set i = i + 1\n    }\n    return 0\n}\n"
           "math_run show() = ? -int64\n")
    r = check_opt(src, tmp_path=tmp_path, args=("alpha", "beta"))
    assert r.returncode == 0
    assert r.stdout.split() == ["2", "alpha", "beta"]


def test_include_and_namespace(tmp_path):
    lib = tmp_path / "mylib.cos"
    lib.write_text("function triple(x) = x * 3\n", encoding="utf-8")
    main = tmp_path / "main.cos"
    main.write_text('#%include = "mylib.cos"\nprint(triple(14))\n', encoding="utf-8")
    from native_support import run_file
    for opt in (0, 2):
        r = run_file(main, opt=opt)
        assert r.returncode == 0, r.stderr
        assert r.stdout.strip() == "42"


def test_kill_and_soft_error(tmp_path):
    src = ('push ({victim} = {"secret"})\nkill{victim} -force\n'
           'print (<{victim}>)\nmath_run err_count() = ? -int64\n'
           'if up = (ok) goto (push ({e} = {(in = up)}))\nprint (<{e}>)\n')
    r = check_opt(src, tmp_path=tmp_path)
    assert r.returncode == 0, r.stderr
    lines = [ln for ln in r.stdout.replace("\r\n", "\n").split("\n") if ln]
    assert lines[-1] == "1"
