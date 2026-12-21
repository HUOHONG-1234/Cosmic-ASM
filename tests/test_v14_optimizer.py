"""v14 (T1/T2): optimiser v2 behaviour tests for the bootstrap and stage0 compilers.

Drives the native tools only. Builds stage1.cbc with stage0 cosmicc (default -O0)
and checks folding, #%no-precompute* directives, error preservation and CLI levels.
"""

from __future__ import annotations

import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_NATIVE = _REPO_ROOT / "native" / "build"
_SUFFIX = ".exe" if os.name == "nt" else ""


def _tool(name: str) -> Path:
    return _NATIVE / f"{name}{_SUFFIX}"


COSMIC = _tool("cosmic")
COSMICC = _tool("cosmicc")
COSMICVM = _tool("cosmicvm")
ASM = _REPO_ROOT / "native" / "front" / "asm" / "cosmicc.cos"


def _run(cmd: list[str], timeout: int = 600) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=timeout)


def _opcodes(cbc: bytes) -> list[str]:
    """Disassemble with `cosmic dump` and return the mnemonic list."""
    with tempfile.NamedTemporaryFile(suffix=".cbc", delete=False) as f:
        f.write(cbc)
        path = f.name
    try:
        r = _run([str(COSMIC), "dump", path])
        assert r.returncode == 0, r.stderr
        names = []
        for line in r.stdout.decode("utf-8", "replace").splitlines():
            m = re.match(r"\s*\d+:\s+([a-z_0-9]+)", line)
            if m:
                names.append(m.group(1))
        return names
    finally:
        os.unlink(path)


def _run_cbc(cbc: bytes) -> subprocess.CompletedProcess:
    with tempfile.NamedTemporaryFile(suffix=".cbc", delete=False) as f:
        f.write(cbc)
        path = f.name
    try:
        return _run([str(COSMICVM), path])
    finally:
        os.unlink(path)


@unittest.skipUnless(COSMIC.is_file() and COSMICC.is_file() and COSMICVM.is_file() and ASM.is_file(),
                     "native toolchain not built")
class OptimizerV2Tests(unittest.TestCase):
    stage1: Path
    _tmp: tempfile.TemporaryDirectory

    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory()
        cls.stage1 = Path(cls._tmp.name) / "stage1.cbc"
        r = _run([str(COSMICC), str(ASM), "-o", str(cls.stage1)])
        if r.returncode != 0:
            raise unittest.SkipTest(r.stderr.decode("utf-8", "replace")[:200])

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def work(self) -> Path:
        return Path(self._tmp.name)

    def compile(self, source: str, level: int, *, stage0: bool = True) -> bytes:
        src = self.work() / "src.cos"
        out = self.work() / f"out_{'s0' if stage0 else 's1'}_{level}.cbc"
        src.write_text(source, encoding="utf-8")
        if stage0:
            cmd = [str(COSMICC), f"-O{level}", str(src), "-o", str(out)]
        else:
            cmd = [str(COSMICVM), str(self.stage1), "--", f"-O{level}", str(src), "-o", str(out)]
        r = _run(cmd)
        self.assertEqual(r.returncode, 0, r.stderr.decode("utf-8", "replace"))
        return out.read_bytes()

    def assert_semantics(self, source: str, expected_stdout: str, exit_code: int = 0) -> None:
        outs = []
        for level in (0, 1, 2):
            cbc = self.compile(source, level)
            r = _run_cbc(cbc)
            self.assertEqual(r.returncode, exit_code, f"-O{level}: {r.stderr!r}")
            if exit_code == 0:
                self.assertEqual(r.stdout.decode().replace("\r\n", "\n"), expected_stdout, f"-O{level}")
            outs.append(cbc)
        return outs

    def test_o0_is_default_and_matches_stage0(self):
        source = 'print(2 + 3 * 4)\n'
        src = self.work() / "def.cos"
        src.write_text(source, encoding="utf-8")
        a = self.work() / "def.cbc"
        r = _run([str(COSMICC), str(src), "-o", str(a)])
        self.assertEqual(r.returncode, 0, r.stderr)
        b = self.compile(source, 0, stage0=False)
        self.assertEqual(a.read_bytes(), b)

    def test_o2_empty_then_branch_with_else(self):
        source = (
            "function f()\n{\n    if (1)\n    {\n    }\n    else\n    {\n        return 99\n    }\n"
            "    return 42\n}\nmath_run f() = ? -int64\n"
            "if up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n")
        self.assert_semantics(source, "42\n")

    def test_o2_preserves_bitwise_mode_errors_and_div_fold(self):
        for source in ("print(5 & 3)\n", "print(5 << 2)\n"):
            o0 = self.compile(source, 0)
            o2 = self.compile(source, 2)
            self.assertNotEqual(_run_cbc(o0).returncode, 0, source)
            self.assertNotEqual(_run_cbc(o2).returncode, 0, source)
            s2 = self.compile(source, 2, stage0=False)
            self.assertNotEqual(_run_cbc(s2).returncode, 0, "stage1 " + source)
        self.assert_semantics(
            "#%math = int64\nmath_run 10 / 2 & 3 = ? -int64\n"
            "if up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "1\n")
        self.assert_semantics(
            "#%math = int64\nmath_run (4 / 4) | 5 = ? -int64\n"
            "if up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "5\n")

    def test_o2_local_const_prop_and_strength(self):
        local = ("function f()\n{\n    let a = 5\n    let b = 7\n    return a + b\n}\n"
                 "math_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n")
        self.assert_semantics(local, "12\n")
        o0 = self.compile(local, 0)
        o2 = self.compile(local, 2)
        self.assertIn("load_local", _opcodes(o0))
        self.assertNotIn("load_local", _opcodes(o2))
        self.assertNotIn("add", _opcodes(o2))
        self.assertLess(len(o2), len(o0))

        strength = ("var G = args_count()\nfunction f()\n{\n    let x = (G == G)\n    return x + 0\n}\n"
                    "math_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n")
        self.assert_semantics(strength, "1\n")
        s0 = self.compile(strength, 0)
        s2 = self.compile(strength, 2)
        self.assertIn("add", _opcodes(s0))
        self.assertNotIn("add", _opcodes(s2))

    def test_o2_builtin_precompute_and_global_prop(self):
        source = ('var G = 42\nprint(G)\nvar S = "abc"\nprint(hex_encode(S))\nprint(strlen(S))\n'
                  'print(hex_encode(sha256_hex("abc")))\nprint(base64_encode("hi"))\nprint(crc32("123456789"))\n')
        expected = ("42\n616263\n3\n62613738313662663866303163666561343134313430646535646165323232336230303336316133393631373761396362343130666636316632303031356164\n"
                    "aGk=\n3421780262\n")
        self.assert_semantics(source, expected)
        o0 = self.compile(source, 0)
        o2 = self.compile(source, 2)
        self.assertGreater(_opcodes(o0).count("call"), 0)
        self.assertEqual(_opcodes(o2).count("call"), 0)
        self.assertEqual(_opcodes(o2).count("load_global"), 0)

    def test_o1_peephole_and_o2_unreachable_blocks(self):
        peep = ("var G = args_count()\nfunction p()\n{\n    let y = G\n    return y\n}\n"
                "math_run p() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n")
        self.assert_semantics(peep, "0\n")
        p0 = self.compile(peep, 0)
        p1 = self.compile(peep, 1)
        self.assertIn("load_local", _opcodes(p0))
        self.assertNotIn("load_local", _opcodes(p1))
        self.assertIn("dup", _opcodes(p1))

        dead = ("function q()\n{\n    if (1)\n    {\n        return 10\n    }\n    else\n    {\n"
                "        return 20\n    }\n}\n"
                "math_run q() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n")
        self.assert_semantics(dead, "10\n")
        d0 = self.compile(dead, 0)
        d2 = self.compile(dead, 2)
        self.assertLess(len(d2), len(d0))

    def test_o2_folds_arithmetic_and_shrinks(self):
        source = 'print(2 + 3 * 4)\n'
        o0 = self.compile(source, 0)
        o2 = self.compile(source, 2)
        self.assertLess(len(o2), len(o0))
        ops2 = _opcodes(o2)
        self.assertNotIn("add", ops2)
        self.assertNotIn("mul", ops2)
        self.assertEqual(_run_cbc(o2).stdout.strip(), b"14")

    def test_folding_semantics_match_vm(self):
        self.assert_semantics("#%math = int64\nprint(-7 // 2)\nprint(-7 % 2)\nprint(7 // -2)\nprint(7 % -2)\n",
                              "-4\n1\n-4\n-1\n")
        self.assert_semantics("#%math = float64\nprint(7 / 2)\nprint(1 / 4)\n", "3.5\n0.25\n")
        self.assert_semantics("#%math = int64\nprint(~5)\nprint(2 ** 10)\nprint(-(3 + 4))\nprint(not 0)\n",
                              "-6\n1024\n-7\n1\n")
        self.assert_semantics("print(<{\"a\"} (and) {\"b\"} (and) {\"c\"} (and) {\"d\"}>)\n", "abcd\n")

    def test_uint32_wrap_uses_program_default_mode(self):
        # no MATH_MODE instruction precedes these expressions: the optimiser must
        # start in the program's default mode (#%math = uint32), not float64.
        src = ("#%math = uint32\nmath_run 0 - 1 = ? -uint32\nif up = (ok) goto (push ({w} = {(in = up)}))\n"
               "print (<{w}>)\nmath_run (0 - 1) >> 1 = ? -uint32\nif up = (ok) goto (push ({s} = {(in = up)}))\nprint (<{s}>)\n")
        self.assert_semantics(src, "4294967295\n2147483647\n")

    def test_div_folds_to_f64_constant(self):
        cbc = self.compile("#%math = float64\nprint(1 / 4)\n", 2)
        self.assertNotIn("div", _opcodes(cbc))
        self.assertIn("0.25", _run_cbc(cbc).stdout.decode())

    def test_errors_are_not_folded_away(self):
        for source in ("#%math = int64\nmath_run 1 // 0 = ? -int64\n",
                       "#%math = int64\nmath_run 1 << 64 = ? -int64\n",
                       "#%math = int64\nmath_run 11 % 0 = ? -int64\n"):
            o0 = self.compile(source, 0)
            o2 = self.compile(source, 2)
            self.assertNotEqual(_run_cbc(o0).returncode, 0, source)
            self.assertNotEqual(_run_cbc(o2).returncode, 0, source)

    def test_no_precompute_next_keeps_computation(self):
        plain = "print(2 + 3)\n"
        frozen = "#%no-precompute-next\nprint(2 + 3)\n"
        o2_plain = self.compile(plain, 2)
        o2_frozen = self.compile(frozen, 2)
        o0 = self.compile(frozen, 0)
        self.assertNotIn("add", _opcodes(o2_plain))
        self.assertIn("add", _opcodes(o2_frozen))
        self.assertEqual(len(o2_frozen), len(o0))  # directive emits no code at -O0
        self.assertEqual(_run_cbc(o2_frozen).stdout.strip(), b"5")

    def test_no_precompute_variable_keeps_line(self):
        plain = "#%math = int64\nvar x = {\"0\"}\nmath_run {x} + (2 + 3) = ? -int64\nif up = (ok) goto (push ({y} = {(in = up)}))\nprint (<{y}>)\n"
        frozen = "#%no-precompute x\n" + plain
        o2_plain = self.compile(plain, 2)
        o2_frozen = self.compile(frozen, 2)
        self.assertEqual(_opcodes(o2_plain).count("add"), 1)  # only x + 5
        self.assertEqual(_opcodes(o2_frozen).count("add"), 2)  # 2 + 3 kept
        self.assertEqual(_run_cbc(o2_frozen).stdout.strip(), b"5")

    def test_stage1_matches_stage0_byte_for_byte(self):
        sources = [
            'print(2 + 3 * 4)\n',
            "#%math = int64\nprint(-7 // 2)\nprint(-7 % 2)\n",
            "#%math = uint32\nmath_run 0 - 1 = ? -uint32\nif up = (ok) goto (push ({w} = {(in = up)}))\nprint (<{w}>)\n",
            'print(<{"a"} (and) {"b"} (and) {"c"}>)\n',
            "print(5 & 3)\n",
            "print(5 << 2)\n",
            "function f()\n{\n    let a = 5\n    let b = 7\n    return a + b\n}\n"
            "math_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n",
            'var G = 42\nprint(G)\nvar S = "abc"\nprint(hex_encode(S))\nprint(strlen(S))\n',
            "print(crc32(\"123456789\"))\nprint(base64_encode(\"hi\"))\n",
            "function q()\n{\n    if (1)\n    {\n        return 10\n    }\n    else\n    {\n        return 20\n    }\n}\n"
            "math_run q() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n",
            "#%no-precompute-next\nprint(2 + 3)\n",
        ]
        for level in (1, 2):
            for source in sources:
                self.assertEqual(self.compile(source, level, stage0=True),
                                 self.compile(source, level, stage0=False), f"-O{level} {source!r}")

    def test_bad_level_rejected_by_both(self):
        src = self.work() / "badlevel.cos"
        src.write_text("print(1)\n", encoding="utf-8")
        out = self.work() / "bad.cbc"
        r = _run([str(COSMICC), "-O9", str(src), "-o", str(out)])
        self.assertEqual(r.returncode, 2)
        r = _run([str(COSMICC), "--opt=9", str(src), "-o", str(out)])
        self.assertEqual(r.returncode, 2)
        r = _run([str(COSMICVM), str(self.stage1), "--", "-O9", str(src), "-o", str(out)])
        self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
