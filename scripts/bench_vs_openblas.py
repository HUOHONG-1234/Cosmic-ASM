#!/usr/bin/env python3
"""v22.5: head-to-head against OpenBLAS 0.3.34 (C/Fortran BLAS library).

OpenBLAS is the DGEMM/DGEMV kernel that NumPy uses on this machine (see
scripts/bench_vs_python.py). This script compiles a small C harness against
the OpenBLAS import library and times, in the same process run:

  * cblas_dgemm / cblas_dgemv with 1 thread and with the library default
    (OPENBLAS_NUM_THREADS: unset = all cores),
  * Cosmic matrix_mul / matrix_vec_mul at the same sizes, with 1 thread and
    with the auto thread count, both in the default strict IEEE mode and with
    #%fma = on (+ #%reassoc for the reduction-free GEMM it is the same code).

Sizes: 256^3, 512^3, 1024^3 for DGEMM; 512x512 for DGEMV. Runs are interleaved
(one OpenBLAS round, one Cosmic round, repeated) and the best of --rounds is
kept for each side, because the machine is noisy.

Usage:
    python scripts/bench_vs_openblas.py [--openblas DIR] [--reps 5] [--rounds 3]
                                       [--json]
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_matmul as bm  # noqa: E402
import bench_v22 as b22  # noqa: E402

HARNESS_C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "cblas.h"

static double wall_s(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "dgemm";
    int n = argc > 2 ? atoi(argv[2]) : 256;
    int reps = argc > 3 ? atoi(argv[3]) : 5;
    double *A = (double *)malloc((size_t)n * n * sizeof(double));
    double *B = (double *)malloc((size_t)n * n * sizeof(double));
    double *C = (double *)malloc((size_t)n * n * sizeof(double));
    double *x = (double *)malloc((size_t)n * sizeof(double));
    double *y = (double *)malloc((size_t)n * sizeof(double));
    if (!A || !B || !C || !x || !y) return 2;
    for (int i = 0; i < n; i++) {
        x[i] = 1.25 - (i % 17) * 0.125;
        for (int j = 0; j < n; j++) {
            double v = ((i + j) % 7) * 0.5 + 1.0;
            A[(size_t)i * n + j] = v;
            B[(size_t)i * n + j] = v;
        }
    }
    memset(C, 0, (size_t)n * n * sizeof(double));
    memset(y, 0, (size_t)n * sizeof(double));
    int gemm = strcmp(mode, "dgemm") == 0;
    double elems = gemm ? (double)n * n * n : (double)n * n;

    for (int w = 0; w < 2; w++) {
        if (gemm)
            cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, n, n, n, 1.0,
                        A, n, B, n, 0.0, C, n);
        else
            cblas_dgemv(CblasRowMajor, CblasNoTrans, n, n, 1.0, A, n, x, 1, 0.0, y, 1);
    }
    double best = 1e30;
    for (int r = 0; r < reps; r++) {
        double t0 = wall_s();
        if (gemm)
            cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, n, n, n, 1.0,
                        A, n, B, n, 0.0, C, n);
        else
            cblas_dgemv(CblasRowMajor, CblasNoTrans, n, n, 1.0, A, n, x, 1, 0.0, y, 1);
        double dt = wall_s() - t0;
        if (dt < best) best = dt;
    }
    printf("%.9f %.9f\n", best * 1e9 / elems, gemm ? C[0] : y[0]);
    return 0;
}
'''

GEMV_COS = """#%math = float64
@EXTRA@function fill(n)
{
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {
        let j = 0
        while (j < n)
        {
            set m[i * n + j] = ((i + j) % 7) * 0.5 + 1.0
            set j = j + 1
        }
        set i = i + 1
    }
    return m
}
function fillx(n)
{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {
        set a[i] = 1.25 - (i % 17) * 0.125
        set i = i + 1
    }
    return a
}
function bench(n, reps)
{
    let A = fill(n)
    let x = fillx(n)
    let W = matrix_vec_mul(A, x)
    let best = 0.0
    let r = 0
    while (r < reps)
    {
        let t0 = cpu_cycles()
        let y = matrix_vec_mul(A, x)
        let t1 = cpu_cycles()
        let d = (t1 - t0) * 1.0
        if (r == 0)
        {
            set best = d
        }
        else
        {
            if (d < best)
            {
                set best = d
            }
        }
        set r = r + 1
    }
    print(W[0])
    return best / (n * n)
}
var cpo = bench(@N@, @REPS@)
print(cpo)
"""


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _gcc() -> str:
    for c in (shutil.which("gcc"),
              r"C:\Users\Admin\AppData\Local\GnuCOBOL\mingw64\bin\gcc.exe"):
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_openblas: gcc not found")


def _find_openblas(arg: str | None) -> Path:
    cands = [arg, os.environ.get("OPENBLAS_DIR"), r"D:\ASM\openblas"]
    for c in cands:
        if c and (Path(c) / "include" / "cblas.h").is_file():
            return Path(c)
    raise SystemExit("bench_vs_openblas: OpenBLAS dir not found (pass --openblas DIR)")


def _cosmic_gemv(cosmic, tmp, tsc_mhz, extra, n, reps, tag, runs):
    src = tmp / f"{tag}.cos"
    src.write_text(GEMV_COS.replace("@EXTRA@", extra).replace("@N@", str(n))
                   .replace("@REPS@", str(reps)), encoding="utf-8")
    exe = tmp / (tag + (".exe" if sys.platform == "win32" else ""))
    r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
    if r.returncode != 0:
        raise RuntimeError(f"AOT build failed ({tag}):\n{r.stderr.decode('utf-8', 'replace')}")
    best = None
    check = None
    for _ in range(runs):
        r = _run([exe])
        if r.returncode != 0:
            raise RuntimeError(f"run failed ({tag}):\n{r.stderr.decode('utf-8', 'replace')}")
        lines = r.stdout.decode().strip().splitlines()
        check = lines[0]
        ns = float(lines[-1]) / tsc_mhz * 1000.0
        if best is None or ns < best:
            best = ns
    return best, check


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--openblas", default=None, help="dir with include/cblas.h and lib/")
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--rounds", type=int, default=3, help="interleaved rounds (best kept)")
    ap.add_argument("--sizes", default="256,512,1024")
    ap.add_argument("--gemv-size", type=int, default=512)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--gate", action="store_true",
                    help="exit non-zero unless openblas / cosmic_fma >= 1.00x on every row")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    ob = _find_openblas(args.openblas)
    gcc = _gcc()

    results: dict = {}

    with tempfile.TemporaryDirectory(prefix="bench_vs_openblas_") as td:
        tmp = Path(td)
        tsc_mhz = b22.calibrate_tsc(cosmic, tmp)

        # Build the C harness against the OpenBLAS import library.
        (tmp / "harness.c").write_text(HARNESS_C, encoding="utf-8")
        imp = None
        for cand in ("lib/libopenblas.dll.a", "lib/libopenblas.a"):
            if (ob / cand).is_file():
                imp = ob / cand
                break
        if imp is None:
            print(f"no OpenBLAS import library under {ob}", file=sys.stderr)
            return 2
        harness = tmp / ("harness.exe" if sys.platform == "win32" else "harness")
        r = _run([gcc, "-O2", "-I", ob / "include", tmp / "harness.c", imp, "-o", harness])
        if r.returncode != 0:
            print("harness build failed:\n" + r.stderr.decode("utf-8", "replace"),
                  file=sys.stderr)
            return 1
        for dll in (ob / "bin").glob("*.dll"):
            shutil.copy2(dll, tmp / dll.name)

        env_all = dict(os.environ)
        env_all.pop("OPENBLAS_NUM_THREADS", None)
        env_1 = dict(env_all)
        env_1["OPENBLAS_NUM_THREADS"] = "1"

        # One harness run per call: the interleaved rounds loop below runs
        # OpenBLAS once and Cosmic once per round, so both sides get the same
        # number of samples (an inner rounds loop here gave OpenBLAS
        # rounds**2 processes against Cosmic's rounds).
        def ob_run(mode, n):
            r = _run([harness, mode, str(n), str(args.reps)], cwd=tmp, env=env_all)
            if r.returncode != 0:
                raise RuntimeError(r.stderr.decode("utf-8", "replace"))
            return float(r.stdout.decode().split()[0])

        def ob_run1(mode, n):
            r = _run([harness, mode, str(n), str(args.reps)], cwd=tmp, env=env_1)
            if r.returncode != 0:
                raise RuntimeError(r.stderr.decode("utf-8", "replace"))
            return float(r.stdout.decode().split()[0])

        sizes = [int(x) for x in args.sizes.split(",") if x]

        for n in sizes:
            row = results.setdefault(f"dgemm_{n}", {})
            for rnd in range(args.rounds):
                row["openblas_1t"] = min(row.get("openblas_1t", 1e30), ob_run1("dgemm", n))
                row["openblas_auto"] = min(row.get("openblas_auto", 1e30), ob_run("dgemm", n))
                for label, extra in (("cosmic_jit", ""), ("cosmic_fma", "#%fma = on\n")):
                    ns1, _ = bm._cosmic_bench(cosmic, tmp, tsc_mhz, extra + "#%threads = 1\n",
                                              n, args.reps, f"mm_{n}_{label}_1", 1)
                    row[f"{label}_1t"] = min(row.get(f"{label}_1t", 1e30), ns1)
                    nsa, _ = bm._cosmic_bench(cosmic, tmp, tsc_mhz, extra, n, args.reps,
                                              f"mm_{n}_{label}_auto", 1)
                    row[f"{label}_auto"] = min(row.get(f"{label}_auto", 1e30), nsa)
            for k, v in row.items():
                print(f"dgemm n={n:<5} {k:<16} {v:.5f} ns/op  ({2.0 * n ** 3 / v:.1f} GFLOP/s)",
                      flush=True)

        gv = args.gemv_size
        row = results.setdefault(f"dgemv_{gv}", {})
        for rnd in range(args.rounds):
            row["openblas_1t"] = min(row.get("openblas_1t", 1e30), ob_run1("dgemv", gv))
            row["openblas_auto"] = min(row.get("openblas_auto", 1e30), ob_run("dgemv", gv))
            for label, extra in (("cosmic_jit", ""), ("cosmic_fma", "#%fma = on\n")):
                ns1, _ = _cosmic_gemv(cosmic, tmp, tsc_mhz, extra + "#%threads = 1\n",
                                      gv, args.reps, f"gemv_{gv}_{label}_1", 1)
                row[f"{label}_1t"] = min(row.get(f"{label}_1t", 1e30), ns1)
                nsa, _ = _cosmic_gemv(cosmic, tmp, tsc_mhz, extra, gv, args.reps,
                                      f"gemv_{gv}_{label}_auto", 1)
                row[f"{label}_auto"] = min(row.get(f"{label}_auto", 1e30), nsa)
        for k, v in row.items():
            print(f"dgemv n={gv:<5} {k:<16} {v:.5f} ns/op  ({2.0 * gv ** 2 / v:.1f} GFLOP/s)",
                  flush=True)

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "results": results}, indent=2))
        return 0

    print("ns/op (best of interleaved rounds):")
    print(f"{'op':<12}{'threads':<8}{'openblas':>12}{'cosmic_jit':>12}{'cosmic_fma':>12}"
          f"{'openblas/cosmic_fma':>22}")
    gate_ok = True
    worst = float("inf")
    for key, row in results.items():
        op, n = key.split("_")
        for th in ("1t", "auto"):
            obs = row.get(f"openblas_{th}")
            cj = row.get(f"cosmic_jit_{th}")
            cf = row.get(f"cosmic_fma_{th}")
            ratio = obs / cf if obs and cf else float("nan")
            if not (ratio >= 1.0):
                gate_ok = False
            if ratio < worst:
                worst = ratio
            print(f"{op + ' ' + n:<12}{th:<8}{obs:>12.5f}{cj:>12.5f}{cf:>12.5f}"
                  f"{ratio:>21.2f}x")
    if args.gate:
        print(f"GATE: {'PASS' if gate_ok else 'FAIL'} (worst openblas/cosmic_fma = {worst:.2f}x, need >= 1.00x on 8 rows)")
        return 0 if gate_ok else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
