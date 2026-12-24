#!/usr/bin/env python3
"""v17 floating-point loop benchmark: interpreter vs loop JIT vs x64 AOT.

Runs a scalar kernel (`x = x * a + b` plus an int induction variable) in
float64 and float32 modes and reports cycles per loop iteration (measured with
the `cpu_cycles()` builtin around the whole loop, divided by the iteration
count).  The acceptance target is <= 15 cycles/op for JIT and AOT on both
precision modes; the interpreter is printed only as a reference baseline.

Usage:
    python scripts/bench_float.py [--iters N] [--reps R] [--json]

Exit code 0 when JIT and AOT both reach the target on this machine (win-x64
AOT only; on other platforms the AOT row is skipped).
"""

from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TARGET = 15.0  # cycles/op ceiling for JIT and AOT


def _tool(name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    return ROOT / "native" / "build" / f"{name}{suffix}"


KERNEL = """#%math = {mode}
function spin(n)
{{
    let x = 1.0
    let i = 0
    while (i < n)
    {{
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }}
    return x
}}
var t0 = cpu_cycles()
var r = spin({iters})
var t1 = cpu_cycles()
print((t1 - t0) / {iters})
print(r)
"""


def _run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=ROOT)


def _cycles_from(stdout: str) -> float:
    lines = [ln for ln in stdout.strip().splitlines() if ln.strip()]
    return float(lines[-2])


def _measure(cmd: list[str], reps: int) -> float:
    samples = []
    for _ in range(reps):
        r = _run(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"failed: {' '.join(cmd)}\n{r.stderr.decode('utf-8', 'replace')}")
        samples.append(_cycles_from(r.stdout.decode("utf-8", "replace")))
    return min(samples)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--iters", type=int, default=20_000_000)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--cpu", default="auto", choices=("auto", "v1", "v1b", "v2", "v2a"),
                    help="CosmicCPU tier for JIT/AOT codegen (default auto = host)")
    args = ap.parse_args(argv)

    cosmic = _tool("cosmic")
    if not cosmic.is_file():
        print(f"missing tool: {cosmic}", file=sys.stderr)
        return 2

    results: dict[str, dict[str, float]] = {}
    ok = True
    with tempfile.TemporaryDirectory(prefix="bench_float_") as td:
        tmp = Path(td)
        for mode in ("float64", "float32"):
            src = tmp / f"spin_{mode}.cos"
            src.write_text(KERNEL.format(mode=mode, iters=args.iters), encoding="utf-8")
            row: dict[str, float] = {}

            row["interpreter"] = _measure(
                [str(cosmic), "run", str(src), "--no-cache", "--no-jit", "-O0"], args.reps)
            row["jit"] = _measure(
                [str(cosmic), "run", str(src), "--no-cache", "--jit-threshold", "1", "-O2",
                 "--cpu", args.cpu], args.reps)

            if sys.platform == "win32":
                exe = tmp / f"spin_{mode}.exe"
                r = _run([str(cosmic), "build", str(src), "--x64", "-O2", "-q", "-o", str(exe),
                          "--cpu", args.cpu])
                if r.returncode != 0:
                    print(r.stderr.decode("utf-8", "replace"), file=sys.stderr)
                    return 2
                row["aot"] = _measure([str(exe)], args.reps)
            results[mode] = row

            for key in ("jit", "aot"):
                if key in row and row[key] > TARGET:
                    ok = False

    if args.json:
        print(json.dumps({"target": TARGET, "cpu": args.cpu, "cycles_per_op": results}, indent=2))
    else:
        print(f"target: JIT and AOT <= {TARGET:.0f} cycles/op (cpu={args.cpu})")
        print(f"{'mode':<8} {'interpreter':>12} {'jit':>10} {'aot':>10}")
        for mode, row in results.items():
            aot = f"{row['aot']:.2f}" if "aot" in row else "n/a"
            print(f"{mode:<8} {row['interpreter']:>12.2f} {row['jit']:>10.2f} {aot:>10}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
