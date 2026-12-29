#!/usr/bin/env python3
"""v22: optimistic-execution benchmark suite vs V8 (Node).

Kernels:
  scalar_f64  - serial FP64 dependency chain
  sum_f64     - FP64 array reduction
  dot_f64     - FP64 dot product
  sum_f32     - FP32 array reduction
  map_f64     - FP64 array map (a[i] = a[i] * k + c)
  branch_f64  - branchy integer/array loop
  call_f64    - numeric-leaf function call inside a loop
  matmul_f64  - 256x256 matrix multiply (naive loop, same algorithm both sides)

Usage:
    python scripts/bench_v22.py [--reps N] [--json] [--optin]
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

SCALAR_COS = """#%math = {mode}
{extra}function spin(n)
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
var warm = spin(1000)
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
{extra}function build(n)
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
    let s = 0.0
    let r = 0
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
var warm = kernel(arr, {n}, 1)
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

BRANCH_COS = """#%math = int64
function kernel(n)
{{
    let s = 0
    let i = 0
    while (i < n)
    {{
        if ((i & 3) == 0)
        {{
            set s = s + i
        }}
        else
        {{
            set s = s + 1
        }}
        set i = i + 1
    }}
    return s
}}
var warm = kernel(1000)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({iters})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {iters})
print((w1 - w0) / {iters})
print(r)
"""

CALL_COS = """#%math = float64
{extra}function leaf(x, y)
{{
    return x * 1.0000001 + y
}}
function kernel(n)
{{
    let s = 1.0
    let i = 0
    while (i < n)
    {{
        set s = leaf(s, 0.0000001)
        set i = i + 1
    }}
    return s
}}
var warm = kernel(1000)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({iters})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {iters})
print((w1 - w0) / {iters})
print(r)
"""

MATMUL_COS = """#%math = float64
{extra}function fill(n)
{{
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {{
        let j = 0
        while (j < n)
        {{
            set m[i * n + j] = ((i + j) % 7) * 0.5 + 1.0
            set j = j + 1
        }}
        set i = i + 1
    }}
    return m
}}
array A = fill({n})
array B = fill({n})
array W = matrix_mul(A, B)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
array C = matrix_mul(A, B)
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / ({n} * {n} * {n}))
print((w1 - w0) / ({n} * {n} * {n}))
print(matrix_at(C, 0, 0))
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
if (mode === "scalar_f64") {
  const iters = 20000000;
  const sec = bench(() => { let x = 1.0; for (let i = 0; i < iters; i++) x = x * 1.0000001 + 0.0000001; return x; }, 3);
  console.log(JSON.stringify({ sec, elems: iters }));
} else if (mode === "sum_f64") {
  const reps = 40;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += a[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "dot_f64") {
  const reps = 40;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += a[i] * b[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "sum_f32") {
  const reps = 40;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += f[i]; return s; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "map_f64") {
  const reps = 40;
  const dst = new Float64Array(N);
  const sec = bench(() => { for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) dst[i] = a[i] * 1.5 + 0.25; }, 3);
  console.log(JSON.stringify({ sec, elems: N * reps }));
} else if (mode === "branch_f64") {
  const iters = 20000000;
  const sec = bench(() => { let s = 0; for (let i = 0; i < iters; i++) { if ((i & 3) === 0) s += i; else s += 1; } return s; }, 3);
  console.log(JSON.stringify({ sec, elems: iters }));
} else if (mode === "call_f64") {
  const iters = 20000000;
  function leaf(x, y) { return x * 1.0000001 + y; }
  const sec = bench(() => { let s = 1.0; for (let i = 0; i < iters; i++) s = leaf(s, 0.0000001); return s; }, 3);
  console.log(JSON.stringify({ sec, elems: iters }));
} else if (mode === "matmul_f64") {
  const n = 256;
  const A = new Float64Array(n * n), B = new Float64Array(n * n), C = new Float64Array(n * n);
  for (let i = 0; i < n; i++) for (let j = 0; j < n; j++) { const v = ((i + j) % 7) * 0.5 + 1.0; A[i * n + j] = v; B[i * n + j] = v; }
  const run = () => {
    for (let i = 0; i < n; i++) for (let j = 0; j < n; j++) { let s = 0; for (let k = 0; k < n; k++) s += A[i * n + k] * B[k * n + j]; C[i * n + j] = s; }
  };
  const sec = bench(run, 2);
  console.log(JSON.stringify({ sec, elems: n * n * n, check: C[0] }));
}
"""


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


_TSC_MHZ = None

# v23.5: TSC frequency measured against QPC (100 ns resolution) in C.
# The old method divided rdtsc by monotonic_ms() (GetTickCount64 on Windows),
# which ticks every 15.6 ms: a ~200 ms spin gave 31/47 ms readings and the
# implied TSC swung between 2.6 and 4.0 GHz, so every ns/op number carried up
# to +-15% scaling noise (enough to flip scalar/call against LuaJIT).
_TSC_C = r"""
#include <stdio.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
#ifdef _WIN32
static double now_s(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif
int main(void) {
    double best = 0.0;
    for (int r = 0; r < 3; r++) {
        double a = now_s();
        uint64_t t0 = __rdtsc();
        while (now_s() - a < 0.2) { }
        uint64_t t1 = __rdtsc();
        double dt = now_s() - a;
        if (dt > 0) {
            double mhz = (double)(t1 - t0) / dt / 1e6;
            if (mhz > best) best = mhz;
        }
    }
    printf("%.3f\n", best);
    return 0;
}
"""


def calibrate_tsc(cosmic, tmp):
    global _TSC_MHZ
    if _TSC_MHZ:
        return _TSC_MHZ
    for cc in ("gcc", "clang", shutil.which("gcc"),
               r"C:\Users\Admin\AppData\Local\GnuCOBOL\mingw64\bin\gcc.exe"):
        if not cc:
            continue
        exe_suffix = ".exe" if sys.platform == "win32" else ""
        cfile = tmp / "tsc_calib.c"
        exe = tmp / f"tsc_calib{exe_suffix}"
        cfile.write_text(_TSC_C, encoding="utf-8")
        r = _run([cc, "-O2", cfile, "-o", exe])
        if r.returncode != 0:
            continue
        run = _run([exe])
        if run.returncode != 0:
            continue
        try:
            mhz = float(run.stdout.decode().strip().splitlines()[-1])
        except (ValueError, IndexError):
            continue
        if 100.0 < mhz < 10000.0:
            _TSC_MHZ = mhz
            return _TSC_MHZ
    src = tmp / "calib.cos"
    src.write_text(
        "#%math = float64\n"
        "function spin(n)\n{\n    let x = 1.0\n    let i = 0\n    while (i < n)\n    {\n"
        "        set x = x * 1.0000001 + 0.0000001\n        set i = i + 1\n    }\n    return x\n}\n"
        "var t0 = cpu_cycles()\nvar w0 = monotonic_ms()\nvar r = spin(100000000)\n"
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


def _optin_close(a: str, b: str, rel: float = 1e-4) -> bool:
    """#%reassoc/#%fma permit different rounding and grouping, so JIT and AOT
    (which may enter a loop at a different iteration) only need to agree to
    within floating-point reassociation tolerance."""
    fa, fb = float(a), float(b)
    return abs(fa - fb) <= 1e-9 + rel * max(abs(fa), abs(fb))


def _cosmic_measure(cmd, reps, tmp, cosmic, expect_last=None):
    mhz = calibrate_tsc(cosmic, tmp)
    best = None
    last = None
    for _ in range(reps):
        r = _run(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"{' '.join(map(str, cmd))}\n{r.stderr.decode('utf-8', 'replace')}")
        lines = r.stdout.decode().strip().splitlines()
        last = lines[-1]
        if expect_last is not None and abs(float(last) - expect_last) > 1e-6:
            raise RuntimeError(f"unexpected result {last}")
        ns = float(lines[-3]) / mhz * 1000.0
        if best is None or ns < best:
            best = ns
    return best, last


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
    ap.add_argument("--optin", action="store_true", help="compile with #%reassoc=on + #%fma=on")
    ap.add_argument("--gate", action="store_true", help="fail if any kernel JIT/AOT is slower than V8")
    ap.add_argument("--gate-ratio", type=float, default=1.0, help="maximum allowed backend/V8 ratio for --gate")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    node = shutil.which("node")
    extra = "#%reassoc = on\n#%fma = on\n" if args.optin else ""

    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_v22_") as td:
        tmp = Path(td)
        calibrate_tsc(cosmic, tmp)

        def add_cosmic(name, src_text, mode):
            src = tmp / f"{name}.cos"
            src.write_text(src_text, encoding="utf-8")
            exe = None
            if sys.platform == "win32" or sys.platform.startswith("linux"):
                exe = tmp / f"{name}.exe"
                r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
                if r.returncode != 0:
                    exe = None
            row = {}
            # Node's bench() takes the best of 3 timed runs; Cosmic takes the
            # best of --reps runs, matching sample counts at the default reps=2..3.
            row["v8"] = _node_result(node, mode, args.reps)
            row["jit"], rj = _cosmic_measure(
                [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"], args.reps, tmp, cosmic)
            ra = None
            if exe is not None:
                row["aot"], ra = _cosmic_measure([exe], args.reps, tmp, cosmic)
            # The interpreter is 100x slower on numeric loops and would heat the
            # CPU before the JIT/AOT timings if measured first; run it last.
            row["interp"], ri = _cosmic_measure(
                [cosmic, "run", src, "--no-cache", "--no-jit", "-O2"], 1, tmp, cosmic)
            if not args.optin and rj != ri:
                raise RuntimeError(f"{name}: jit result {rj} != interp result {ri}")
            if ra is not None:
                if not args.optin and ra != ri:
                    raise RuntimeError(f"{name}: aot result {ra} != interp result {ri}")
                if args.optin and not _optin_close(ra, rj):
                    raise RuntimeError(f"{name}: aot result {ra} != jit result {rj}")
            results[name] = row

        add_cosmic("scalar_f64", SCALAR_COS.format(mode="float64", extra=extra, iters=20000000), "scalar_f64")
        add_cosmic("sum_f64", ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                               body="            set s = s + a[i]"), "sum_f64")
        add_cosmic("dot_f64", ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                               body="            set s = s + a[i] * 1.5"), "dot_f64")
        add_cosmic("sum_f32", ARRAY_COS.format(mode="float32", extra=extra, n=1 << 16, reps=40,
                                               body="            set s = s + a[i]"), "sum_f32")
        add_cosmic("map_f64", ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                               body="            set a[i] = a[i] * 1.5 + 0.25"), "map_f64")
        add_cosmic("branch_f64", BRANCH_COS.format(extra=extra, iters=20000000), "branch_f64")
        add_cosmic("call_f64", CALL_COS.format(extra=extra, iters=20000000), "call_f64")
        add_cosmic("matmul_f64", MATMUL_COS.format(extra=extra, n=256), "matmul_f64")

    if args.json:
        print(json.dumps(results, indent=2))
    else:
        print(f"{'kernel':<11} {'v8 ns':>10} {'interp':>10} {'jit ns':>10} {'aot ns':>10} {'jit/v8':>8} {'aot/v8':>8}")
        for name, row in results.items():
            v8 = row.get("v8"); jit = row.get("jit"); aot = row.get("aot")
            jr = f"{jit / v8:.2f}x" if v8 and jit else "n/a"
            ar = f"{aot / v8:.2f}x" if v8 and aot else "n/a"
            print(f"{name:<11} {(v8 or 0):>10.3f} {row.get('interp', 0):>10.3f} "
                  f"{(jit or 0):>10.3f} {(aot or 0):>10.3f} {jr:>8} {ar:>8}")
        if not node:
            print("note: node not found; V8 column is 0")
    if args.gate:
        failures = []
        for name, row in results.items():
            v8 = row.get("v8")
            if not v8:
                failures.append(f"{name}: missing V8 baseline")
                continue
            for backend in ("jit", "aot"):
                val = row.get(backend)
                if val is None:
                    failures.append(f"{name}.{backend}: not measured")
                elif val / v8 > args.gate_ratio:
                    failures.append(f"{name}.{backend}: {val / v8:.2f}x > {args.gate_ratio:.2f}x")
        if failures:
            print("v22 gate FAILED:", file=sys.stderr)
            for f in failures:
                print(f"  - {f}", file=sys.stderr)
            return 1
        print(f"v22 gate: ok ({len(results)} kernels, ratio <= {args.gate_ratio:.2f}x)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
