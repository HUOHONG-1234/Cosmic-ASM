#!/usr/bin/env python3
"""v22.1/v22.4: benchmark the Cosmic ASM numeric kernels against GCC -O3 C.

Compiles one C file with the same eight kernels as scripts/bench_v22.py under
`-O3`, `-O3 -march=native` and `-O3 -march=native -ffast-math`, times them with
QueryPerformanceCounter, and compares against the Cosmic ASM JIT (default IEEE,
`#%fma = on`, and `#%reassoc = on` + `#%fma = on`; v22.4 reassoc is real
execution only, folding needs `#%fold` and is not measured here).

`gcc_fast_fair` is the same fast-math build with the loop constants behind
volatile globals (like `msvc_aggr_fair`): it separates "GCC got faster because
it reassociates/vectorizes" from "GCC folded the loop away". Reports ns/op,
core cycles/op and cosmic/gcc ratios.

Usage:
    python scripts/bench_vs_gcc.py [--reps N] [--cc gcc] [--json]
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_v22 as b22  # noqa: E402
import bench_roofline as roof  # noqa: E402

C_SOURCE = r"""
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static double now_sec(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}
#else
#include <time.h>
static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
#endif

#define N 65536
static double a[N], dst[N];
static float fa[N];
static volatile double sink;

static double kernel_scalar(void) {
    double x = 1.0;
    for (int i = 0; i < 20000000; i++) x = x * 1.0000001 + 0.0000001;
    return x;
}
static double kernel_sum(void) {
    double s = 0.0;
    for (int r = 0; r < 40; r++)
        for (int i = 0; i < N; i++) s = s + a[i];
    return s;
}
static double kernel_dot(void) {
    double s = 0.0;
    for (int r = 0; r < 40; r++)
        for (int i = 0; i < N; i++) s = s + a[i] * 1.5;
    return s;
}
static double kernel_sum_f32(void) {
    double s = 0.0;
    for (int r = 0; r < 40; r++)
        for (int i = 0; i < N; i++) s = s + fa[i];
    return s;
}
static double kernel_map(void) {
    double t = 0.0;
    for (int r = 0; r < 40; r++)
        for (int i = 0; i < N; i++) dst[i] = dst[i] * 1.5 + 0.25;
    for (int i = 0; i < N; i++) t += dst[i];
    return t;
}
static double kernel_branch(void) {
    int64_t s = 0;
    for (int64_t i = 0; i < 20000000; i++) {
        if ((i & 3) == 0) s = s + i;
        else s = s + 1;
    }
    return (double)s;
}
static double leaf(double x, double y) { return x * 1.0000001 + y; }
static double kernel_call(void) {
    double s = 1.0;
    for (int i = 0; i < 20000000; i++) s = leaf(s, 0.0000001);
    return s;
}
static double MA[256 * 256], MB[256 * 256], MC[256 * 256];
static double kernel_matmul(void) {
    const int n = 256;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            double v = ((i + j) % 7) * 0.5 + 1.0;
            MA[i * n + j] = v;
            MB[i * n + j] = v;
        }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            double s = 0.0;
            for (int k = 0; k < n; k++) s = s + MA[i * n + k] * MB[k * n + j];
            MC[i * n + j] = s;
        }
    return MC[0];
}

typedef double (*kernel_fn)(void);
typedef struct { const char *name; kernel_fn fn; double elems; } Entry;

static double bench(kernel_fn fn, int reps) {
    fn();
    fn();
    double best = 1e30;
    for (int r = 0; r < reps; r++) {
        double t0 = now_sec();
        sink = fn();
        double dt = now_sec() - t0;
        if (dt < best) best = dt;
    }
    return best;
}

int main(int argc, char **argv) {
    int reps = argc > 1 ? atoi(argv[1]) : 3;
    for (int i = 0; i < N; i++) {
        a[i] = (i + 1) * 0.5;
        dst[i] = a[i];
        fa[i] = (float)((i + 1) * 0.5);
    }
    Entry entries[] = {
        {"scalar_f64", kernel_scalar, 20000000.0},
        {"sum_f64", kernel_sum, (double)N * 40},
        {"dot_f64", kernel_dot, (double)N * 40},
        {"sum_f32", kernel_sum_f32, (double)N * 40},
        {"map_f64", kernel_map, (double)N * 40},
        {"branch_f64", kernel_branch, 20000000.0},
        {"call_f64", kernel_call, 20000000.0},
        {"matmul_f64", kernel_matmul, 256.0 * 256 * 256},
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
        double sec = bench(entries[i].fn, reps);
        printf("%s %.9f %.9f\n", entries[i].name, sec * 1e9 / entries[i].elems, sink);
    }
    return 0;
}
"""

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]

BUILDS = [
    ("gcc_o3", ["-O3"]),
    ("gcc_native", ["-O3", "-march=native"]),
    ("gcc_fast", ["-O3", "-march=native", "-ffast-math"]),
    ("gcc_fast_fair", ["-O3", "-march=native", "-ffast-math"]),
]

GCC_COLS = ["gcc_o3", "gcc_native", "gcc_fast", "gcc_fast_fair"]


def _fair_source() -> str:
    """C_SOURCE with the loop constants behind volatile globals (same as msvc)."""
    src = C_SOURCE
    src = src.replace("static volatile double sink;",
                      "static volatile double sink;\n"
                      "static volatile double VK = 1.0000001, VC = 0.0000001, VK2 = 1.5, VC2 = 0.25;")
    src = src.replace("1.0000001", "VK").replace("0.0000001", "VC")
    src = src.replace("1.5", "VK2").replace("0.25", "VC2")
    src = src.replace("static volatile double VK = VK, VC = VC, VK2 = VK2, VC2 = VC2;",
                      "static volatile double VK = 1.0000001, VC = 0.0000001, VK2 = 1.5, VC2 = 0.25;")
    return src


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def cosmic_sources(extra: str) -> dict[str, str]:
    return {
        "scalar_f64": b22.SCALAR_COS.format(mode="float64", extra=extra, iters=20000000),
        "sum_f64": b22.ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                        body="            set s = s + a[i]"),
        "dot_f64": b22.ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                        body="            set s = s + a[i] * 1.5"),
        "sum_f32": b22.ARRAY_COS.format(mode="float32", extra=extra, n=1 << 16, reps=40,
                                        body="            set s = s + a[i]"),
        "map_f64": b22.ARRAY_COS.format(mode="float64", extra=extra, n=1 << 16, reps=40,
                                        body="            set a[i] = a[i] * 1.5 + 0.25"),
        "branch_f64": b22.BRANCH_COS.format(extra=extra, iters=20000000),
        "call_f64": b22.CALL_COS.format(extra=extra, iters=20000000),
        "matmul_f64": b22.MATMUL_COS.format(extra=extra, n=256),
    }


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--cc", default="gcc")
    ap.add_argument("--aot", action="store_true", help="also build and time AOT executables (--x64)")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2

    results = {name: {} for name in KERNEL_ORDER}
    with tempfile.TemporaryDirectory(prefix="bench_vs_gcc_") as td:
        tmp = Path(td)
        c_src = tmp / "kernels.c"
        c_src.write_text(C_SOURCE, encoding="utf-8")
        fair_src = tmp / "kernels_fair.c"
        fair_src.write_text(_fair_source(), encoding="utf-8")
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        for label, flags in BUILDS:
            exe = tmp / f"kernels_{label}.exe"
            src = fair_src if label.endswith("_fair") else c_src
            r = _run([args.cc, *flags, src, "-o", exe])
            if r.returncode != 0:
                print(f"gcc build failed ({label}):\n{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                return 1
            rr = _run([exe, str(args.reps)])
            if rr.returncode != 0:
                print(f"gcc run failed ({label})", file=sys.stderr)
                return 1
            for line in rr.stdout.decode().splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[0] in results:
                    results[parts[0]][label] = float(parts[1])

        for label, extra in (("cosmic_jit", ""), ("cosmic_fma", "#%fma = on\n"),
                             ("cosmic_reassoc", "#%reassoc = on\n#%fma = on\n")):
            sources = cosmic_sources(extra)
            for name in KERNEL_ORDER:
                src = tmp / f"{name}_{label}.cos"
                src.write_text(sources[name], encoding="utf-8")
                ns, _ = b22._cosmic_measure(
                    [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"],
                    args.reps, tmp, cosmic)
                results[name][label] = ns
                if args.aot:
                    exe = tmp / f"{name}_{label}.exe"
                    r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
                    if r.returncode != 0:
                        print(f"AOT build failed for {name} ({label}):\n"
                              f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                        return 1
                    ans, _ = b22._cosmic_measure([exe], args.reps, tmp, cosmic)
                    results[name][label + "_aot"] = ans

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results}, indent=2))
        return 0

    cols = GCC_COLS + ["cosmic_jit", "cosmic_fma", "cosmic_reassoc"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_fma_aot", "cosmic_reassoc_aot"]
    print(f"tsc={tsc_mhz:.1f} MHz  core/tsc={core_per_tsc:.3f}  core={core_ghz:.2f} GHz")
    print("ns/op:")
    print(f"{'kernel':<11}" + "".join(f"{c:>18}" for c in cols))
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for c in cols:
            ns = row.get(c)
            cells += f"{ns:>18.3f}" if ns is not None else f"{'-':>18}"
        print(f"{name:<11}{cells}")
    print("core cycles/op:")
    print(f"{'kernel':<11}" + "".join(f"{c:>18}" for c in cols))
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for c in cols:
            ns = row.get(c)
            cells += f"{ns * core_ghz:>18.2f}" if ns is not None else f"{'-':>18}"
        print(f"{name:<11}{cells}")
    variants = [("default", "cosmic_jit"), ("fma", "cosmic_fma"), ("reassoc", "cosmic_reassoc")]
    if args.aot:
        variants += [("default_aot", "cosmic_jit_aot"), ("fma_aot", "cosmic_fma_aot"),
                     ("reassoc_aot", "cosmic_reassoc_aot")]
    print("ratios (cosmic / gcc, <1 means Cosmic is faster):")
    print(f"{'kernel':<11}" + "".join(
        f"{v + '/' + g:>16}" for v, _ in variants for g in GCC_COLS))
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in GCC_COLS:
                cells += f"{row[key] / row[g]:>15.2f}x"
        print(f"{name:<11}{cells}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
