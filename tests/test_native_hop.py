"""v14 (T5): HOP verb rewrite tests, driven through the native front end.

`cosmicc --emit-pre` prints the include-expanded + HOP-expanded source (without a
trailing newline); `cosmic run` executes the rewritten program.
"""

from __future__ import annotations

from native_support import COSMICC, check_opt, require_tools, run_cmd


def emit_pre(tmp_path, source: str) -> str:
    require_tools(COSMICC)
    p = tmp_path / "hop.cos"
    p.write_text(source, encoding="utf-8")
    r = run_cmd([str(COSMICC), "--emit-pre", str(p)])
    assert r.returncode == 0, r.stderr
    return r.stdout


def test_sources_without_hop_verbs_are_untouched(tmp_path):
    src = "#%math = int64\nmath_run 1 + 1 = ? -int64\nprint (<{up}>)\n"
    out = emit_pre(tmp_path, src)
    assert out.rstrip("\n") == src.rstrip("\n")


def test_chinese_verbs_expand_to_existing_statements(tmp_path):
    out = emit_pre(tmp_path, "行数 文本 存 总行\n")
    assert "math_run line_count({" in out
    assert "if up = (ok) goto (push ({" in out
    assert "= {(in = up)}))" in out


def test_particles_are_ignored(tmp_path):
    out = emit_pre(tmp_path, '替换文本 文本 里的 "旧" 为 "新" 存 结果\n')
    assert "replace({zh_" in out
    assert '"旧", "新"' in out
    assert "里的" not in out


def test_array_verbs_use_bare_names(tmp_path):
    out = emit_pre(tmp_path, "数组求和 数据 存 总量\n追加元素 数据 5 存 更多\n")
    assert "math_run array_sum(zh_" in out
    assert "array_sum({" not in out
    assert "= array_push(zh_" in out
    assert "array " in out


def test_math_verbs_wrap_variables(tmp_path):
    out = emit_pre(tmp_path, "平方根 数值 存 根\n幂 底 指数 存 结果\n")
    assert "math_run sqrt({zh_" in out
    assert "math_run pow({zh_" in out


def test_consecutive_steps_get_require_ok_guards(tmp_path):
    out = emit_pre(tmp_path, "行数 文本 存 甲\n行数 文本 存 乙\n行数 文本 存 丙\n")
    assert "require_ok 2" in out and "require_ok 3" in out
    assert out.count("require_ok") == 2


def test_string_literals_are_not_mangled(tmp_path):
    out = emit_pre(tmp_path, '打开 "文本.txt" 存 文本\n')
    assert '"文本.txt"' in out


def test_chinese_names_are_mangled_consistently(tmp_path):
    import re
    out = emit_pre(tmp_path, "行数 文本 存 总行\nprint (<{总行}>)\n")
    assert "文本" not in out and "总行" not in out
    ids = re.findall(r"zh_[0-9a-f]{10}", out)
    distinct = set(ids)
    assert len(distinct) == 2
    assert len([n for n in distinct if ids.count(n) == 2]) == 1


def test_english_verbs_equal_chinese_verbs(tmp_path):
    cn = emit_pre(tmp_path, "行数 data 存 total\n替换文本 data \"a\" \"b\" 存 out\n")
    en = emit_pre(tmp_path, 'count_lines data to total\nreplace_text data "a" "b" to out\n')
    assert cn == en


def test_text_pipeline_runs(tmp_path):
    log = tmp_path / "log.txt"
    log.write_bytes("第一行\n第二行\n第三行".encode("utf-8"))
    src = (
        "#%math = int64\n"
        f'打开 "{log.as_posix()}" 存 文本\n'
        "行数 文本 存 总行\n"
        '查找位置 文本 "第二行" 存 位置\n'
        '替换文本 文本 里的 "第二行" 为 "SECOND" 存 结果\n'
        "print (<{总行}>)\n"
        "print (<{位置}>)\n"
        "print (<{结果}>)\n"
    )
    r = check_opt(src, tmp_path=tmp_path)
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "3" and lines[1] == "10"
    assert lines[2] == "第一行" and lines[3] == "SECOND" and lines[4] == "第三行"


def test_math_and_array_verbs_run(tmp_path):
    src = (
        "#%math = int64\n"
        "array 数据 = [1, 2, 3]\n"
        "数组求和 数据 存 总量\n"
        "数组长度 数据 存 个数\n"
        "填充 4 7 存 满\n"
        "数组求和 满 存 满和\n"
        "print (<{总量}>)\n"
        "print (<{个数}>)\n"
        "print (<{满和}>)\n"
    )
    r = check_opt(src, tmp_path=tmp_path)
    assert r.returncode == 0, r.stderr
    assert r.stdout.splitlines() == ["6", "3", "28"]


def test_require_ok_stops_after_error_status(tmp_path):
    from native_support import run_source
    missing = (tmp_path / "missing.txt").as_posix()
    src = (f'打开 "{missing}" 存 文本\n'
           "行数 文本 存 总行\n"
           'print (<{"不该执行"}>)\n')
    r = run_source(src, tmp_path=tmp_path)
    assert "不该执行" not in r.stdout
