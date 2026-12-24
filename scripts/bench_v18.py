#!/usr/bin/env python3
"""v18 micro-benchmarks: array reduction (SIB path) and scalar fallback.

Reports cycles per element / per iteration for the interpreter, the loop JIT
(`--jit-threshold 1`) and the x64 AOT build, for a fixed-size array kernel.
All variants must produce the same output value.

Usage:
    python scripts/bench_v18.py [--iters N] [--reps R] [--json]
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def _tool(name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    return ROOT / "native" / "build" / f"{name}{suffix}"


ARRAY_KERNEL = """#%math = {mode}
function fill(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = i + 0.5
        set i = i + 1
    }}
    return a
}}
function reduce(a, n)
{{
    let i = 0
    let s = 0.0
    while (i < n)
    {{
        set s = s + a[i]
        set i = i + 1
    }}
    return s
}}
function measure(a, n, reps)
{{
    let t0 = cpu_cycles()
    let r = 0.0
    let rep = 0
    while (rep < reps)
    {{
        set r = r + reduce(a, n)
        set rep = rep + 1
    }}
    let t1 = cpu_cycles()
    return (t1 - t0) / (n * reps)
}}
array arr = fill({n})
print(measure(arr, {n}, {reps}))
print(reduce(arr, {n}))
"""

N = 1 << 16


def _run(cmd):
    return subprocess.run(cmd, capture_output=True, cwd=ROOT)


def _measure(cmd, reps, target):
    samples = []
    for _ in range(reps):
        r = _run(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"failed: {' '.join(cmd)}\n{r.stderr.decode('utf-8', 'replace')}")
        lines = [ln for ln in r.stdout.decode().strip().splitlines() if ln.strip()]
        if float(lines[-1]) != target:
            raise RuntimeError(f"wrong result from {' '.join(cmd)}: {lines[-1]}")
        samples.append(float(lines[-2]))
    return min(samples)


# sum(i + 0.5 for i in range(1024)) in float64 / float32 (exact in both)
def _expected():
    return sum(i + 0.5 for i in range(1 << 16))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--iters", type=int, default=50)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = _tool("cosmic")
    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_v18_") as td:
        tmp = Path(td)
        for mode in ("float64", "float32"):
            src = tmp / f"reduce_{mode}.cos"
            src.write_text(ARRAY_KERNEL.format(mode=mode, n=N, reps=args.iters), encoding="utf-8")
            target = _expected()
            row = {}
            row["interpreter"] = _measure(
                [str(cosmic), "run", str(src), "--no-cache", "--no-jit", "-O2"], args.reps, target)
            row["jit"] = _measure(
                [str(cosmic), "run", str(src), "--no-cache", "--jit-threshold", "1", "-O2"],
                args.reps, target)
            if sys.platform == "win32":
                exe = tmp / f"reduce_{mode}.exe"
                r = _run([str(cosmic), "build", str(src), "--x64", "-O2", "-q", "-o", str(exe)])
                if r.returncode != 0:
                    print(r.stderr.decode("utf-8", "replace"), file=sys.stderr)
                    return 2
                row["aot"] = _measure([str(exe)], args.reps, target)
            results[mode] = row

    if args.json:
        print(json.dumps({"cycles_per_element": results}, indent=2))
    else:
        print(f"{'mode':<8} {'interpreter':>12} {'jit':>10} {'aot':>10}")
        for mode, row in results.items():
            aot = f"{row['aot']:.2f}" if "aot" in row else "n/a"
            print(f"{mode:<8} {row['interpreter']:>12.2f} {row['jit']:>10.2f} {aot:>10}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
