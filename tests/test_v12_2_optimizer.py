"""v12.3: the stage1 optimiser (-O0 / -O1 / -O2) of the self-hosted compiler.

These tests drive the native toolchain directly:

* ``-O0`` (default) must stay byte-identical to the C stage0 compiler;
* ``-O1`` / ``-O2`` must keep the *behaviour* of the program identical;
* ``-O2`` must actually shrink constant expressions;
* bad flags must exit with the documented codes;
* ``cosmic build`` must accept already-compiled ``.cbc`` input (so optimised bytecode
  can go straight into the AOT backend).
"""

from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_NATIVE = _REPO_ROOT / "native" / "build"
_SUFFIX = ".exe" if os.name == "nt" else ""


def _tool(name: str) -> Path | None:
    candidate = _NATIVE / f"{name}{_SUFFIX}"
    return candidate if candidate.is_file() else None


COSMIC = _tool("cosmic")
COSMICC = _tool("cosmicc")
COSMICVM = _tool("cosmicvm")
ASM = _REPO_ROOT / "native" / "front" / "asm" / "cosmicc.cos"


def _run(cmd: list[str], timeout: int = 600) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=timeout)


@unittest.skipUnless(COSMIC and COSMICC and COSMICVM and ASM.is_file(), "native toolchain not built")
class Stage1OptimiserTests(unittest.TestCase):
    stage1: Path
    _tmp: tempfile.TemporaryDirectory

    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory()
        cls.stage1 = Path(cls._tmp.name) / "stage1.cbc"
        build = _run([str(COSMICC), str(ASM), "-o", str(cls.stage1)])
        if build.returncode != 0:
            raise unittest.SkipTest(f"stage0 could not build stage1: {build.stderr.decode('utf-8', 'replace')[:200]}")

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def work(self) -> Path:
        return Path(self._tmp.name)

    def stage1_compile(self, source: Path, level: int, out: Path) -> subprocess.CompletedProcess:
        args = [str(COSMICVM), str(self.stage1), "--"]
        if level:
            args.append(f"-O{level}")
        args += [str(source), "-o", str(out)]
        return _run(args)

    def test_o0_is_byte_identical_to_stage0(self) -> None:
        source = _REPO_ROOT / "native" / "tests" / "bootstrap" / "m2" / "01_arith.cos"
        ref = self.work() / "ref.cbc"
        got = self.work() / "got.cbc"
        self.assertEqual(_run([str(COSMICC), str(source), "-o", str(ref)]).returncode, 0)
        self.assertEqual(self.stage1_compile(source, 0, got).returncode, 0)
        self.assertEqual(ref.read_bytes(), got.read_bytes())

    def test_optimised_levels_keep_the_behaviour(self) -> None:
        source = _REPO_ROOT / "native" / "tests" / "bootstrap" / "m3" / "02_nested_loops.cos"
        base = self.work() / "base.cbc"
        self.assertEqual(_run([str(COSMICC), str(source), "-o", str(base)]).returncode, 0)
        expected = _run([str(COSMICVM), str(base)])
        for level in (1, 2):
            out = self.work() / f"o{level}.cbc"
            self.assertEqual(self.stage1_compile(source, level, out).returncode, 0)
            got = _run([str(COSMICVM), str(out)])
            self.assertEqual(got.returncode, expected.returncode, f"-O{level}")
            self.assertEqual(got.stdout, expected.stdout, f"-O{level}")

    def test_o2_folds_constant_expressions(self) -> None:
        source = self.work() / "arith.cos"
        source.write_text("print (<2 + 3 * 4>)\n", encoding="utf-8", newline="\n")
        o0 = self.work() / "arith0.cbc"
        o2 = self.work() / "arith2.cbc"
        self.assertEqual(self.stage1_compile(source, 0, o0).returncode, 0)
        self.assertEqual(self.stage1_compile(source, 2, o2).returncode, 0)
        dump0 = _run([str(COSMIC), "dump", str(o0)]).stdout.decode("utf-8", "replace").splitlines()
        dump2 = _run([str(COSMIC), "dump", str(o2)]).stdout.decode("utf-8", "replace").splitlines()
        self.assertLess(len(dump2), len(dump0), "-O2 should emit fewer instructions")
        run = _run([str(COSMICVM), str(o2)])
        self.assertEqual(run.stdout.strip(), b"14")

    def test_bad_level_is_rejected(self) -> None:
        source = _REPO_ROOT / "native" / "tests" / "bootstrap" / "m1" / "01_print_text.cos"
        out = self.work() / "bad.cbc"
        proc = _run([str(COSMICVM), str(self.stage1), "--", "-O9", str(source), "-o", str(out)])
        self.assertEqual(proc.returncode, 2)

    def test_build_accepts_cbc_input(self) -> None:
        source = _REPO_ROOT / "native" / "tests" / "bootstrap" / "m1" / "01_print_text.cos"
        cbc = self.work() / "input.cbc"
        self.assertEqual(self.stage1_compile(source, 2, cbc).returncode, 0)
        copy = self.work() / "copy.cbc"
        proc = _run([str(COSMIC), "build", str(cbc), "-o", str(copy)])
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace")[:200])
        self.assertEqual(cbc.read_bytes(), copy.read_bytes())
        run = _run([str(COSMICVM), str(copy)])
        self.assertEqual(run.stdout.strip(), b"hi")


    # ---- v14: C stage0 optimiser + cosmic build/run defaults ----
    def test_stage0_optimizer_levels_and_build_default(self) -> None:
        src = self.work() / "stage0_opt.cos"
        src.write_text("print(2 + 3 * 4)\n", encoding="utf-8")
        o0, o1, o2 = (self.work() / f"s0_{l}.cbc" for l in (0, 1, 2))
        for level, out in ((0, o0), (1, o1), (2, o2)):
            r = _run([str(COSMICC), f"-O{level}", str(src), "-o", str(out)])
            self.assertEqual(r.returncode, 0, r.stderr.decode("utf-8", "replace"))
        self.assertLess(len(o2.read_bytes()), len(o0.read_bytes()))
        self.assertEqual(_run([str(COSMICVM), str(o2)]).stdout.strip(), b"14")
        # stage0 -O1/-O2 must match stage1 -O1/-O2 byte for byte
        for level in (1, 2):
            got = self.work() / f"stage1_{level}.cbc"
            self.assertEqual(self.stage1_compile(src, level, got).returncode, 0)
            self.assertEqual(got.read_bytes(), (o1 if level == 1 else o2).read_bytes())
        # cosmic build defaults to -O2 and -O0 turns optimisation off
        dflt = self.work() / "build_default.cbc"
        build0 = self.work() / "build_o0.cbc"
        self.assertEqual(_run([str(COSMIC), "build", str(src), "-o", str(dflt)]).returncode, 0)
        self.assertEqual(_run([str(COSMIC), "build", "-O0", str(src), "-o", str(build0)]).returncode, 0)
        self.assertEqual(dflt.read_bytes(), o2.read_bytes())
        self.assertEqual(build0.read_bytes(), o0.read_bytes())
        # cosmicc default stays -O0
        c0 = self.work() / "cosmicc_default.cbc"
        self.assertEqual(_run([str(COSMICC), str(src), "-o", str(c0)]).returncode, 0)
        self.assertEqual(c0.read_bytes(), o0.read_bytes())


if __name__ == "__main__":
    unittest.main()
