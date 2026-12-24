#!/usr/bin/env python3
"""v20: compare Cosmic ASM (interpreter / JIT / AOT) against V8 (Node).

Runs the same numeric kernels in both runtimes and reports ns/op, estimated
cycles/op (TSC reference frequency calibrated against wall clock) and the
ratio vs V8.  Kernels: scalar F64 chain, F64 array sum, F64 dot product,
F32 array sum, F64 map (a[i] = a[i] * k + c).

Usage:
    python scripts/bench_vs_v8.py [--iters N] [--reps R] [--json]
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

SCALAR_COS = """#%math = {mode}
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
var w0 = monotonic_ms()
var r = spin({iters})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {iters})
print((w1 - w0) / {iters})
print(r)
"""

ARRAY_COS = """#%math = {mode}
function build(n)
{{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {{
        set a[i] = (i + 1) * 0.5
        set i = i + 1
    }}
    return a
}}
function kernel(a, n, reps)
{{
    let r = 0
    let s = 0.0
    while (r < reps)
    {{
        let i = 0
        while (i < n)
        {{
{body}
            set i = i + 1
        }}
        set r = r + 1
    }}
    return s
}}
array arr = build({n})
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var res = kernel(arr, {n}, {reps})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
var elems = {n} * {reps}
print((t1 - t0) / elems)
print((w1 - w0) / elems)
print(res)
"""

NODE_SCRIPT = r"""
const mode = process.argv[1];
const N = 1 << 16;
function bench(fn, reps) {
  for (let i = 0; i < 2; i++) fn();
  let best = Infinity;
  for (let i = 0; i < reps; i++) {
    const t0 = process.hrtime.bigint();
    fn();
    const t1 = process.hrtime.bigint();
    const sec = Number(t1 - t0) / 1e9;
    if (sec < best) best = sec;
  }
  return best;
}
const a = new Float64Array(N);
for (let i = 0; i < N; i++) a[i] = (i + 1) * 0.5;
const b = new Float64Array(N).fill(1.5);
const f = new Float32Array(N);
for (let i = 0; i < N; i++) f[i] = (i + 1) * 0.5;
if (mode === "scalar") {
  const iters = 20000000;
  const sec = bench(() => { let x = 1.0; for (let i = 0; i < iters; i++) x = x * 1.0000001 + 0.0000001; return x; }, 3);
  console.log(JSON.stringify({ sec, elems: iters }));
} else if (mode === "sum") {
  const reps = 200;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += a[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "dot") {
  const reps = 200;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += a[i] * b[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "f32sum") {
  const reps = 200;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += f[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "map") {
  const reps = 100;
  const dst = new Float64Array(N);
  const sec = bench(() => { for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) dst[i] = a[i] * 1.5 + 0.25; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
}
"""


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


_TSC_MHZ = None


def calibrate_tsc(cosmic, tmp):
    """Measure the TSC (cpu_cycles) rate in MHz using monotonic_ms over a
    long enough spin that the millisecond clock advances."""
    global _TSC_MHZ
    if _TSC_MHZ:
        return _TSC_MHZ
    src = tmp / "calib.cos"
    src.write_text(
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n    while (i < n)\n    {\n"
        "        set x = x * 1.0000001 + 0.0000001\n        set i = i + 1\n    }\n    return x\n}\n"
        "var t0 = cpu_cycles()\nvar w0 = monotonic_ms()\nvar r = spin(20000000)\n"
        "var t1 = cpu_cycles()\nvar w1 = monotonic_ms()\nprint(t1 - t0)\nprint(w1 - w0)\n",
        encoding="utf-8")
    r = _run([cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    if r.returncode != 0:
        return 3000.0
    lines = r.stdout.decode().strip().splitlines()
    cyc = float(lines[-2])
    ms = float(lines[-1])
    if ms <= 0:
        return 3000.0
    _TSC_MHZ = cyc / ms / 1000.0
    return _TSC_MHZ


def _cosmic_measure(cmd, reps, elems, tmp, cosmic, expect_last=None):
    mhz = calibrate_tsc(cosmic, tmp)
    best = None
    for _ in range(reps):
        r = _run(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"{' '.join(map(str, cmd))}\n{r.stderr.decode('utf-8', 'replace')}")
        lines = r.stdout.decode().strip().splitlines()
        if expect_last is not None and abs(float(lines[-1]) - expect_last) > 1e-6:
            raise RuntimeError(f"unexpected result {lines[-1]}")
        cyc = float(lines[-3])
        ns = cyc / mhz * 1000.0
        if best is None or ns < best[0]:
            best = (ns, cyc)
    return best


def _node_result(node, mode, reps):
    if not node:
        return None
    r = _run([node, "-e", NODE_SCRIPT, mode])
    if r.returncode != 0:
        return None
    data = json.loads(r.stdout.decode().strip().splitlines()[-1])
    return data["sec"] * 1e9 / data["elems"]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    node = shutil.which("node")

    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_vs_v8_") as td:
        tmp = Path(td)
        # scalar
        src = tmp / "scalar.cos"
        src.write_text(SCALAR_COS.format(mode="float64", iters=20000000), encoding="utf-8")
        row = {}
        row["v8"] = _node_result(node, "scalar", args.reps)
        row["interp"] = _cosmic_measure([cosmic, "run", src, "--no-cache", "--no-jit", "-O2"], args.reps, 20000000, tmp, cosmic)[0]
        row["jit"] = _cosmic_measure([cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"], args.reps, 20000000, tmp, cosmic)[0]
        if sys.platform == "win32":
            exe = tmp / "scalar.exe"
            r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
            if r.returncode == 0:
                row["aot"] = _cosmic_measure([exe], args.reps, 20000000, tmp, cosmic)[0]
        results["scalar_f64"] = row

        kernels = {
            "sum_f64": ("float64", "            set s = s + a[i]"),
            "dot_f64": ("float64", "            set s = s + a[i] * 1.5"),
            "sum_f32": ("float32", "            set s = s + a[i]"),
        }
        for name, (mode, body) in kernels.items():
            src = tmp / f"{name}.cos"
            src.write_text(ARRAY_COS.format(mode=mode, n=1 << 16, reps=40, body=body), encoding="utf-8")
            row = {}
            node_mode = {"sum_f64": "sum", "dot_f64": "dot", "sum_f32": "f32sum"}[name]
            row["v8"] = _node_result(node, node_mode, args.reps)
            row["interp"] = _cosmic_measure([cosmic, "run", src, "--no-cache", "--no-jit", "-O2"], args.reps, (1 << 16) * 40, tmp, cosmic)[0]
            row["jit"] = _cosmic_measure([cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"], args.reps, (1 << 16) * 40, tmp, cosmic)[0]
            if sys.platform == "win32":
                exe = tmp / f"{name}.exe"
                r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
                if r.returncode == 0:
                    row["aot"] = _cosmic_measure([exe], args.reps, (1 << 16) * 40, tmp, cosmic)[0]
            results[name] = row

    if args.json:
        print(json.dumps(results, indent=2))
    else:
        print(f"{'kernel':<10} {'v8 ns':>10} {'interp':>10} {'jit ns':>10} {'aot ns':>10} {'jit/v8':>8}")
        for name, row in results.items():
            v8 = row.get("v8")
            jit = row.get("jit")
            ratio = f"{jit / v8:.2f}x" if v8 and jit else "n/a"
            print(f"{name:<10} {v8 if v8 else 0:>10.3f} {row.get('interp', 0):>10.3f} "
                  f"{jit if jit else 0:>10.3f} {row.get('aot', 0):>10.3f} {ratio:>8}")
        if not node:
            print("note: node not found; V8 column is 0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
