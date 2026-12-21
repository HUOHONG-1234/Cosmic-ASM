#!/usr/bin/env python3
"""v14 differential fuzzer for the optimiser.

Generates random valid programs and checks:
  * stage0 -O0 and -O2 produce the same stdout / exit code on the VM;
  * stage0 and stage1 produce byte-identical -O1 / -O2 bytecode.

Standard library only. Exit code 0 when every seed passes.
"""

from __future__ import annotations

import argparse
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def tool(native_dir: Path, name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    return native_dir / f"{name}{suffix}"


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=ROOT, timeout=120)


def gen_int_expr(rng: random.Random, depth: int) -> str:
    if depth <= 0:
        return str(rng.randint(-9, 9))
    kind = rng.randrange(7)
    a = gen_int_expr(rng, depth - 1)
    b = gen_int_expr(rng, depth - 1)
    if kind == 0:
        return f"({a} + {b})"
    if kind == 1:
        return f"({a} - {b})"
    if kind == 2:
        return f"({a} * {b})"
    if kind == 3:
        return f"({a} // ({rng.randint(1, 5)}))"
    if kind == 4:
        return f"({a} % ({rng.randint(1, 5)}))"
    if kind == 5:
        return f"({a} + 0)"
    return f"(-({a}))"


def gen_program(rng: random.Random) -> str:
    lines: list[str] = []
    for _ in range(4):
        lines.append(f"print({gen_int_expr(rng, 2)})")
    n = rng.randint(2, 4)
    lines.append("function fuzz(seed)")
    lines.append("{")
    for i in range(n):
        if rng.random() < 0.5:
            lines.append(f"    let x{i} = {rng.randint(-6, 9)}")
        else:
            lines.append(f"    let x{i} = seed + {rng.randint(0, 5)}")
    cond = rng.choice(["1", "0", "seed >= 0"])
    lines.append(f"    if ({cond})")
    lines.append("    {")
    lines.append(f"        return x0 + {rng.randint(0, 3)}")
    lines.append("    }")
    lines.append("    else")
    lines.append("    {")
    lines.append(f"        return x0 * {rng.randint(0, 2)}")
    lines.append("    }")
    lines.append("}")
    lines.append("math_run fuzz(7) = ? -int64")
    lines.append("if up = (ok) goto (push ({r} = {(in = up)}))")
    lines.append("print (<{r}>)")
    text = "".join(rng.choice("abcXYZ0123") for _ in range(rng.randint(0, 8)))
    lines.append(f'print(hex_encode("{text}"))')
    lines.append(f'print(crc32("{text}"))')
    lines.append(f'print(sha256_hex("{text}"))')
    return "\n".join(lines) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--seeds", type=int, default=25)
    ap.add_argument("--seed-start", type=int, default=1)
    ap.add_argument("--native-dir", default=str(ROOT / "native" / "build"))
    ap.add_argument("--stage1-source", default=str(ROOT / "native" / "front" / "asm" / "cosmicc.cos"))
    ap.add_argument("--keep", default="", help="keep generated files in this directory")
    args = ap.parse_args()

    nd = Path(args.native_dir).resolve()
    cosmicc = tool(nd, "cosmicc")
    cosmicvm = tool(nd, "cosmicvm")
    for t in (cosmicc, cosmicvm):
        if not t.is_file():
            print(f"missing tool: {t}", file=sys.stderr)
            return 2
    stage1_source = Path(args.stage1_source).resolve()
    keep = Path(args.keep).resolve() if args.keep else None
    if keep:
        keep.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="fuzz_opt_") as td:
        tmp = Path(td)
        stage1 = tmp / "stage1.cbc"
        r = run([str(cosmicc), str(stage1_source), "-o", str(stage1)])
        if r.returncode != 0:
            print("failed to build stage1.cbc", file=sys.stderr)
            sys.stderr.buffer.write(r.stderr)
            return 2
        failures = 0
        for idx in range(args.seed_start, args.seed_start + args.seeds):
            rng = random.Random(idx)
            src_text = gen_program(rng)
            src = (keep / f"seed{idx}.cos") if keep else (tmp / f"seed{idx}.cos")
            src.write_text(src_text, encoding="utf-8")
            outs: dict[tuple[str, int], Path] = {}
            ok = True
            for level in (0, 1, 2):
                p = (keep / f"seed{idx}.s0.o{level}.cbc") if keep else (tmp / f"s{idx}.s0.o{level}.cbc")
                r = run([str(cosmicc), f"-O{level}", str(src), "-o", str(p)])
                if r.returncode != 0:
                    print(f"FAIL seed {idx}: cosmicc -O{level} failed: {r.stderr.decode('utf-8', 'replace').strip()}")
                    failures += 1
                    ok = False
                    break
                outs[("s0", level)] = p
            if not ok:
                continue
            for level in (1, 2):
                p = (keep / f"seed{idx}.s1.o{level}.cbc") if keep else (tmp / f"s{idx}.s1.o{level}.cbc")
                r = run([str(cosmicvm), str(stage1), "--", f"-O{level}", str(src), "-o", str(p)])
                if r.returncode != 0:
                    print(f"FAIL seed {idx}: stage1 -O{level} failed: {r.stderr.decode('utf-8', 'replace').strip()}")
                    failures += 1
                    continue
                outs[("s1", level)] = p
            for level in (1, 2):
                if ("s1", level) in outs and outs[("s0", level)].read_bytes() != outs[("s1", level)].read_bytes():
                    print(f"FAIL seed {idx}: stage0/stage1 -O{level} byte mismatch")
                    failures += 1
            res = {}
            for level in (0, 2):
                r = run([str(cosmicvm), str(outs[("s0", level)])])
                res[level] = (r.returncode, r.stdout)
            if res[0] != res[2]:
                print(f"FAIL seed {idx}: -O0 vs -O2 differ: {res[0]!r} vs {res[2]!r}")
                failures += 1
        if failures:
            print(f"fuzz_opt: {failures} failure(s)")
            return 1
        print(f"fuzz_opt: {args.seeds} seed(s) passed (-O0/-O2 semantics, stage0/stage1 -O1/-O2 bytes)")
        return 0


if __name__ == "__main__":
    sys.exit(main())
