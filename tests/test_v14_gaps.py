"""v14 (M5): coverage for older language features, directives, and examples.

These cases exercise features that predate v14 but lacked native golden
coverage after the Python interpreter was removed: ``#atom``, ``tape_*``,
``#%precision``, namespaces/``#%use``, ``#%target``/``--target``, soft error
accounting, and deterministic ``examples/*.cos`` at -O0 and -O2.
"""

from __future__ import annotations

import sys

from native_support import (
    COSMIC,
    ROOT,
    check_opt,
    compile_source,
    require_tools,
    run_cmd,
    run_file,
    run_source,
)

EXAMPLES = [
    "advanced_math",
    "aes128",
    "atom_chain",
    "atom_counter",
    "bitops",
    "bubble_sort",
    "caesar",
    "crypto_demo",
    "euler_identity",
    "fibonacci",
    "full_syntax",
    "linear_algebra",
    "machin",
    "miller_rabin",
    "numerical",
    "pi_machin",
    "scientific_tape",
    "sha256",
    "sort4",
    "v10_omega",
    "v7_features",
    "v9_delta",
    "vigenere",
]


def _run(source: str, tmp_path, expected: str, *, name: str = "prog.cos") -> None:
    r = check_opt(source, tmp_path=tmp_path, name=name)
    assert r.returncode == 0, r.stderr
    assert r.stdout.replace("\r\n", "\n") == expected


def test_atom_examples(tmp_path):
    for name, expected in (("atom_counter.cos", "3\n"), ("atom_chain.cos", "22\n")):
        path = ROOT / "examples" / name
        for opt in (0, 2):
            r = run_file(path, opt=opt)
            assert r.returncode == 0, (name, opt, r.stderr)
            assert r.stdout.replace("\r\n", "\n") == expected, (name, opt, r.stdout)


def test_tape_write_move_read_and_left_expansion(tmp_path):
    src = """tape_create (t)
tape_write (t) = {7}
tape_move (t) = (right)
tape_write (t) = {9}
tape_move (t) = (left)
tape_read (t) = ?
if up {*} = (7) goto (push ({back} = {"seven"}))
tape_move (t) = (right)
tape_read (t) = ?
if up {*} = (9) goto (push ({fwd} = {"nine"}))
tape_move (t) = (left)
tape_move (t) = (left)
tape_read (t) = ?
if up {*} = (0) goto (push ({left0} = {"zero"}))
print (<{back}>)
print (<{fwd}>)
print (<{left0}>)
"""
    _run(src, tmp_path, "seven\nnine\nzero\n", name="tape.cos")


def test_precision_directive_output_and_header(tmp_path):
    src = """#%math = float64
#%precision = 3
print(1 / 3)
math_run 1 / 3 = ? -float64
if up = (ok) goto (push ({x} = {(in = up)}))
print (<{x}>)
"""
    _run(src, tmp_path, "0.333\n0.333\n", name="prec.cos")
    cbc = compile_source(src, opt=0, tmp_path=tmp_path, name="prec_hdr.cos")
    assert cbc[14] == 3

    bad = run_source("#%precision = 18\nprint(1)\n", tmp_path=tmp_path, name="prec_bad.cos")
    assert bad.returncode == 1
    assert "precision must be between 1 and 17" in bad.stderr


def test_namespace_use_alias_and_qualified_call(tmp_path):
    src = f"""#%namespace = mathx
function twice(x) = x * 2
#%namespace = global
#%use = mathx.twice as dup
print(dup(21))
print(mathx::twice(5))
"""
    _run(src, tmp_path, "42\n10\n", name="ns.cos")


def test_target_directive_and_cli_target_header(tmp_path):
    src = "#%target = linux-x64\nprint(1)\n"
    _run(src, tmp_path, "1\n", name="target_ok.cos")

    bad = run_source("#%target = arm64\nprint(1)\n", tmp_path=tmp_path, name="target_bad.cos")
    assert bad.returncode == 1
    assert "unsupported target 'arm64'" in bad.stderr

    require_tools(COSMIC)
    source = tmp_path / "host.cos"
    out = tmp_path / "host.cbc"
    source.write_text("print(1)\n", encoding="utf-8")
    r = run_cmd([str(COSMIC), "build", str(source), "-o", str(out), "--target", "host", "-q"])
    assert r.returncode == 0, r.stderr
    expected = 1 if sys.platform == "win32" else 2
    assert out.read_bytes()[12] == expected
    r = run_cmd([str(COSMIC), "build", str(source), "-o", str(out), "--target", "portable", "-q"])
    assert r.returncode == 0, r.stderr
    assert out.read_bytes()[12] == 0


def test_soft_error_err_count_and_require_ok(tmp_path):
    soft = """print (<{missing_var}>)
math_run err_count() = ? -int64
if up = (ok) goto (push ({errors} = {(in = up)}))
print (<{errors}>)
"""
    _run(soft, tmp_path, "1\n", name="soft.cos")

    req = 'print (<{missing_var}>)\nrequire_ok 2\nprint (<{"after"}>)\n'
    r = run_source(req, tmp_path=tmp_path, name="require.cos")
    assert r.returncode == 1
    assert "after" not in r.stdout
    assert "HOP step 2 failed" in r.stderr


def test_deterministic_examples_match_at_o0_and_o2(tmp_path):
    for name in EXAMPLES:
        path = ROOT / "examples" / f"{name}.cos"
        results = {}
        for opt in (0, 2):
            r = run_file(path, opt=opt)
            assert r.returncode == 0, (name, opt, r.stderr)
            results[opt] = r.stdout.replace("\r\n", "\n")
        assert results[0] == results[2], f"{name}.cos differs between -O0 and -O2"
