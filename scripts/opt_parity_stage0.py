#!/usr/bin/env python3
"""v14 (T2): stage0 (C) vs stage1 (bootstrap) optimiser parity.

Builds stage1.cbc with the C stage0 compiler (default -O0) and compares, for
every corpus file, the bytecode produced by:

  cosmicc -O<level> file -o a.cbc
  cosmicvm stage1.cbc -- -O<level> file -o b.cbc

Both must be byte-for-byte identical (I4). Exit code 0 only when all match.
Standard library only.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def tool(native_dir: Path, name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    return native_dir / f"{name}{suffix}"


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=ROOT)


def default_corpus() -> list[Path]:
    files = sorted((ROOT / "native" / "tests" / "bootstrap").rglob("*.cos"))
    files += sorted((ROOT / "examples").glob("*.cos"))
    return files


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--level", type=int, choices=(1, 2, 3), default=2)
    ap.add_argument("--native-dir", default=str(ROOT / "native" / "build"))
    ap.add_argument("--files", nargs="*", help="explicit source files (default: bootstrap corpus + examples)")
    ap.add_argument("--timeout", type=int, default=300)
    args = ap.parse_args()

    native_dir = Path(args.native_dir).resolve()
    cosmicc = tool(native_dir, "cosmicc")
    cosmicvm = tool(native_dir, "cosmicvm")
    for t in (cosmicc, cosmicvm):
        if not t.is_file():
            print(f"missing tool: {t}", file=sys.stderr)
            return 2

    files = [Path(f) for f in args.files] if args.files else default_corpus()
    files = [f if f.is_absolute() else (ROOT / f) for f in files]

    with tempfile.TemporaryDirectory(prefix="opt_parity_") as td:
        tmp = Path(td)
        stage1 = tmp / "stage1.cbc"
        asm = ROOT / "native" / "front" / "asm" / "cosmicc.cos"
        r = run([str(cosmicc), str(asm), "-o", str(stage1)])
        if r.returncode != 0 or not stage1.is_file():
            print("failed to build stage1.cbc with stage0 cosmicc:\n" + r.stderr.decode("utf-8", "replace"))
            return 2

        ok = 0
        mismatches = 0
        for idx, src in enumerate(files):
            out0 = tmp / f"s0_{idx}.cbc"
            out1 = tmp / f"s1_{idx}.cbc"
            r0 = run([str(cosmicc), f"-O{args.level}", str(src), "-o", str(out0)])
            r1 = run([str(cosmicvm), str(stage1), "--", f"-O{args.level}", str(src), "-o", str(out1)])
            if r0.returncode != 0 and r1.returncode == r0.returncode and not out0.is_file() and not out1.is_file():
                # both compilers rejected the input identically (e.g. a diagnostics corpus file
                # that is intentionally invalid): parity holds (neither produced bytecode).
                ok += 1
                print(f"REJECT {src.relative_to(ROOT)}: both compilers rc={r0.returncode}")
                continue
            if r0.returncode != 0 or r1.returncode != 0 or not out0.is_file() or not out1.is_file():
                mismatches += 1
                print(f"FAIL {src.relative_to(ROOT)}: stage0 rc={r0.returncode} stage1 rc={r1.returncode}")
                if r0.stderr:
                    print("  stage0: " + r0.stderr.decode("utf-8", "replace").strip().splitlines()[-1])
                if r1.stderr:
                    print("  stage1: " + r1.stderr.decode("utf-8", "replace").strip().splitlines()[-1])
                continue
            a = out0.read_bytes()
            b = out1.read_bytes()
            if a == b:
                ok += 1
            else:
                mismatches += 1
                first = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
                print(f"FAIL {src.relative_to(ROOT)}: stage0={len(a)}B stage1={len(b)}B first diff at {first}")
        total = len(files)
        print(f"opt_parity_stage0 -O{args.level}: {ok}/{total} byte-identical")
        return 0 if mismatches == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
