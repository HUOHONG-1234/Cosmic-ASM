#!/usr/bin/env python3
"""v20: roofline report for the Cosmic ASM numeric kernels.

Measures the same kernels as scripts/bench_vs_v8.py, converts TSC reference
ticks into wall-clock ns and core cycles (calibrating the TSC frequency and
the core/TSC ratio on this machine), then prints each kernel next to its
hardware lower bound from scripts/roofline_model.json:

    strict     = default IEEE semantics (no reassociation, no FMA)
    opt-in     = #%fma / #%reassoc enabled (v2a host only)

Usage:
    python scripts/bench_roofline.py [--reps N] [--json]
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODEL = ROOT / "scripts" / "roofline_model.json"

SCALAR_COS = """#%math = float64
{flags}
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

ARRAY_COS = """#%math = {mode}
{flags}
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
var res = kernel(arr, {n}, {reps})
var t1 = cpu_cycles()
var elems = {n} * {reps}
print((t1 - t0) / elems)
print(res)
"""

CALIB_COS = """#%math = float64
function spin(n)
{
    let x = 1.0
    let i = 0
    while (i < n)
    {
        set x = x * 1.0000001 + 0.0000001
        set i = i + 1
    }
    return x
}
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = spin(20000000)
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print(t1 - t0)
print(w1 - w0)
"""


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


_CALIB_C = r"""
#include <stdio.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
static inline uint64_t rdtsc(void) {
    unsigned lo, hi;
#if defined(__x86_64__) || defined(_M_X64)
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
#else
    lo = hi = 0;
#endif
    return ((uint64_t)hi << 32) | lo;
}
static double now_ms(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}
int main(void) {
    volatile uint64_t sink;
    uint64_t n = 400000000ULL;
    double best = 0.0, best_tsc = 0.0;
    for (int rep = 0; rep < 3; rep++) {
        double a = now_ms();
        uint64_t t0 = rdtsc();
        __asm__ __volatile__(
            "mov $1, %%rax\n\t"
            "mov %1, %%rcx\n\t"
            "1: add $1, %%rax\n\t"
            "dec %%rcx\n\t"
            "jnz 1b\n\t"
            "mov %%rax, %0\n\t"
            : "=r"(sink) : "r"(n) : "rax", "rcx", "cc");
        uint64_t t1 = rdtsc();
        double ms = now_ms() - a;
        if (ms <= 0) continue;
        double core_ghz = (double)n / (ms * 1e6);
        double tsc_ghz = (double)(t1 - t0) / (ms * 1e6);
        double ratio = tsc_ghz > 0 ? core_ghz / tsc_ghz : 1.0;
        if (ratio > best) { best = ratio; best_tsc = tsc_ghz; }
    }
    if (best <= 0) best = 1.0;
    printf("%.6f %.6f\n", best, best_tsc);
    return 0;
}
"""


_CALIB_CACHE = None


def _calib_c(tmp: Path):
    """Run _CALIB_C; return (core_per_tsc, tsc_ghz) or None without a C compiler.

    v23.5: the same run also reports the TSC frequency measured against QPC
    (100 ns ticks) instead of GetTickCount64.  The old cosmic-based method
    divided rdtsc by monotonic_ms() (15.6 ms ticks on Windows), so a ~200 ms
    spin read 31 or 47 ms and the implied TSC swung 2.6-4.0 GHz (+-15% error
    on every ns/op)."""
    global _CALIB_CACHE
    if _CALIB_CACHE is not None:
        return _CALIB_CACHE
    exe_suffix = ".exe" if sys.platform == "win32" else ""
    cfile = tmp / "calib_core.c"
    exe = tmp / f"calib_core{exe_suffix}"
    cfile.write_text(_CALIB_C, encoding="utf-8")
    for cc in ("gcc", "clang"):
        r = _run([cc, "-O2", cfile, "-o", exe])
        if r.returncode != 0:
            continue
        run = _run([exe])
        if run.returncode != 0:
            continue
        try:
            parts = run.stdout.decode().strip().splitlines()[-1].split()
            ratio = float(parts[0])
            tsc_ghz = float(parts[1]) if len(parts) > 1 else 0.0
        except (ValueError, IndexError):
            continue
        if 0.2 < ratio < 10.0:
            _CALIB_CACHE = (ratio, tsc_ghz)
            return _CALIB_CACHE
    _CALIB_CACHE = (1.0, 0.0)
    return _CALIB_CACHE


def _core_per_tsc(tmp: Path) -> float:
    """Measure the core-clock / TSC ratio with a dependent 1-cycle add chain.
    Returns 1.0 when no C compiler is available (then core cycles == TSC)."""
    got = _calib_c(tmp)
    if got and 0.2 < got[0] < 10.0:
        return got[0]
    return 1.0


def _tsc_info(cosmic, tmp):
    """Return (tsc_mhz, core_per_tsc)."""
    got = _calib_c(tmp)
    if got and 100.0 < got[1] * 1000.0 < 10000.0:
        return got[1] * 1000.0, got[0]
    src = tmp / "calib.cos"
    src.write_text(CALIB_COS, encoding="utf-8")
    r = _run([cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])
    mhz = 3000.0
    if r.returncode == 0:
        lines = r.stdout.decode().strip().splitlines()
        cyc = float(lines[-2])
        ms = float(lines[-1])
        if ms > 0:
            mhz = cyc / ms / 1000.0
    return mhz, _core_per_tsc(tmp)


def _measure(cmd, reps):
    best = None
    last = None
    for _ in range(reps):
        r = _run(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"{' '.join(map(str, cmd))}\n{r.stderr.decode('utf-8', 'replace')}")
        lines = r.stdout.decode().strip().splitlines()
        cyc_per = float(lines[-2])
        last = lines[-1]
        if best is None or cyc_per < best:
            best = cyc_per
    return best, last


def _build_aot(cosmic, src, exe, flags):
    r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
    return r.returncode == 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    model = json.loads(MODEL.read_text(encoding="utf-8"))["kernels"]

    results = {}
    with tempfile.TemporaryDirectory(prefix="roofline_") as td:
        tmp = Path(td)
        tsc_mhz, core_per_tsc = _tsc_info(cosmic, tmp)
        variants = [
            ("scalar_f64", "scalar", "strict"),
            ("scalar_f64", "scalar", "fma"),
            ("sum_f64", "sum", "strict"),
            ("sum_f64", "sum", "reassoc"),
            ("dot_f64", "dot", "strict"),
            ("dot_f64", "dot", "reassoc"),
            ("sum_f32", "f32sum", "strict"),
            ("sum_f32", "f32sum", "reassoc"),
        ]
        for kernel, kind, flag in variants:
            key = f"{kernel}:{flag}"
            flags = ""
            if flag == "fma":
                flags = "#%fma = on"
            elif flag == "reassoc":
                flags = "#%reassoc = on"
            if kind == "scalar":
                src = tmp / f"{kernel}_{flag}.cos"
                src.write_text(SCALAR_COS.format(flags=flags, iters=20000000), encoding="utf-8")
                cmd = [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"]
                cyc_per, res = _measure(cmd, args.reps)
                elems = 20000000
            else:
                mode = "float32" if kernel == "sum_f32" else "float64"
                body = {
                    "sum": "            set s = s + a[i]",
                    "dot": "            set s = s + a[i] * 1.5",
                    "f32sum": "            set s = s + a[i]",
                }[kind]
                src = tmp / f"{kernel}_{flag}.cos"
                src.write_text(ARRAY_COS.format(mode=mode, flags=flags, n=1 << 16, reps=40, body=body),
                               encoding="utf-8")
                cmd = [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"]
                cyc_per, res = _measure(cmd, args.reps)
                elems = (1 << 16) * 40
            ns_per = cyc_per / tsc_mhz * 1000.0
            core_cycles = cyc_per * core_per_tsc
            lb = None
            entry = model.get(kernel, {})
            if flag == "strict":
                lb = entry.get("strict_lower_bound_cycles_per_op",
                               entry.get("strict_lower_bound_cycles_per_elem"))
            elif flag == "fma":
                lb = entry.get("fma_lower_bound")
            else:
                lb = entry.get("reassoc_lower_bound")
            ratio = (core_cycles / lb) if lb else None
            results[key] = {
                "tsc_cycles_per": cyc_per,
                "ns_per": ns_per,
                "core_cycles_per": core_cycles,
                "lower_bound": lb,
                "x_of_lower_bound": ratio,
                "result": res,
            }

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc, "kernels": results}, indent=2))
    else:
        print(f"tsc={tsc_mhz:.1f} MHz  core/tsc={core_per_tsc:.3f}  (cycles are TSC reference ticks)")
        print(f"{'kernel':<20} {'ns/op':>10} {'core cyc':>10} {'lower bound':>12} {'x LB':>8}")
        for key, row in results.items():
            lb = f"{row['lower_bound']:.2f}" if row["lower_bound"] else "-"
            xr = f"{row['x_of_lower_bound']:.2f}x" if row["x_of_lower_bound"] else "-"
            print(f"{key:<20} {row['ns_per']:>10.3f} {row['core_cycles_per']:>10.3f} {lb:>12} {xr:>8}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
