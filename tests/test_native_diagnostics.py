"""v14 (T5): native `cosmic check` / compile diagnostics golden tests."""

from __future__ import annotations

import json
from pathlib import Path

from native_support import COSMIC, require_tools, run_cmd


def _check(path: Path, *extra: str):
    return run_cmd([str(COSMIC), "check", *extra, str(path)])


def test_text_diagnostic_has_message_location_source_and_caret(tmp_path):
    require_tools(COSMIC)
    bad = tmp_path / "bad.cos"
    bad.write_text("print(1)\nif (1 == 1)\n{\n    print(2)\n", encoding="utf-8")
    r = _check(bad)
    assert r.returncode == 1
    err = r.stderr
    assert err.startswith("error: ")
    assert f"--> {bad}:" in err
    assert "|" in err and "^" in err
    # the offending source line is shown next to its line number
    assert any("|" in line and ("print" in line or "{" in line or "if" in line) for line in err.splitlines())


def test_caret_points_at_first_non_whitespace(tmp_path):
    require_tools(COSMIC)
    bad = tmp_path / "indent.cos"
    bad.write_text("    math_run {a} + = ? -int64\n", encoding="utf-8")
    r = _check(bad)
    assert r.returncode == 1
    lines = r.stderr.splitlines()
    caret = next(ln for ln in lines if "^" in ln)
    src_line = next(ln for ln in lines if "math_run" in ln)
    # caret sits under the first non-whitespace column of the displayed source line
    prefix = src_line[:src_line.index("math_run")]
    assert caret.index("^") == len(prefix)


def test_json_diagnostic_structure_and_escaping(tmp_path):
    require_tools(COSMIC)
    bad = tmp_path / "bad.cos"
    bad.write_text("#x\\y\n", encoding="utf-8")
    r = _check(bad, "--json")
    assert r.returncode == 1
    data = json.loads(r.stdout)
    assert list(data) == ["diagnostics"]
    d = data["diagnostics"][0]
    assert set(d) == {"file", "line", "message", "severity"}
    assert d["line"] == 1 and d["severity"] == "error"
    assert "\\" in d["message"]
    assert r.stderr == ""


def test_valid_source_and_missing_file(tmp_path):
    require_tools(COSMIC)
    good = tmp_path / "good.cos"
    good.write_text('print("ok")\n', encoding="utf-8")
    r = _check(good)
    assert r.returncode == 0 and r.stdout == "" and r.stderr == ""
    rj = _check(good, "--json")
    assert rj.returncode == 0 and json.loads(rj.stdout) == {"diagnostics": []}
    missing = tmp_path / "missing.cos"
    r = _check(missing)
    assert r.returncode == 1 and "error:" in r.stderr
    rj = _check(missing, "--json")
    assert rj.returncode == 1 and json.loads(rj.stdout)["diagnostics"][0]["severity"] == "error"


def test_build_reports_compile_errors_with_diagnostic(tmp_path):
    require_tools(COSMIC)
    bad = tmp_path / "bad.cos"
    bad.write_text("if (1 == 1)\n{\nprint(1)\n", encoding="utf-8")
    r = run_cmd([str(COSMIC), "build", str(bad), "-o", str(tmp_path / "out.cbc")])
    assert r.returncode == 1
    assert "error:" in r.stderr and "^" in r.stderr
    assert not (tmp_path / "out.cbc").exists()
