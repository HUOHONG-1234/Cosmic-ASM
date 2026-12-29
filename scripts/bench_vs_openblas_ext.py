#!/usr/bin/env python3
"""Extended head-to-head against OpenBLAS 0.3.34 (and its LAPACK).

Complements scripts/bench_vs_openblas.py (the 8-row hard gate) with:
  * larger DGEMM / DGEMV sizes (2048^3, 4096^3, GEMV 1024/2048/4096),
  * level-1 BLAS: ddot / dasum (Cosmic dot / array_sum),
  * elementwise matrix ops: daxpy -> matrix_add, dscal -> matrix_scale,
    dnrm2 -> matrix_norm("fro") (over the same number of elements),
  * LAPACK: dgetrf -> matrix_det, dgetrf+dgetri -> matrix_inverse.

OpenBLAS is timed with QueryPerformanceCounter in a C harness, Cosmic with
cpu_cycles() inside an AOT (-O2, #%fma = on) program, both converted to
ns per element/op using the calibrated TSC frequency.  Runs are interleaved
(OpenBLAS round then Cosmic round, --rounds times) and the best is kept.

Usage:
    python scripts/bench_vs_openblas_ext.py [--openblas DIR] [--reps 5]
        [--rounds 3] [--gemm-sizes 2048] [--gemv-sizes 1024,2048]
        [--vec-size 1048576] [--mat-size 1024] [--lapack-sizes 64,128,256]
        [--sections gemm,gemv,vec,mat,lapack] [--json]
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
import bench_v22 as b22  # noqa: E402

EXT_HARNESS_C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "cblas.h"
#include "lapacke.h"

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
    enum { M_GEMM = 0, M_GEMV, M_DDOT, M_DAXPY, M_DSCAL, M_DASUM, M_DNRM2, M_DGETRF, M_DGETRI,
           M_OUTADD, M_OUTSCALE };
    int id = -1;
    if (!strcmp(mode, "dgemm")) id = M_GEMM;
    else if (!strcmp(mode, "dgemv")) id = M_GEMV;
    else if (!strcmp(mode, "ddot")) id = M_DDOT;
    else if (!strcmp(mode, "daxpy")) id = M_DAXPY;
    else if (!strcmp(mode, "dscal")) id = M_DSCAL;
    else if (!strcmp(mode, "dasum")) id = M_DASUM;
    else if (!strcmp(mode, "dnrm2")) id = M_DNRM2;
    else if (!strcmp(mode, "dgetrf")) id = M_DGETRF;
    else if (!strcmp(mode, "dgetri")) id = M_DGETRI;
    else if (!strcmp(mode, "outadd")) id = M_OUTADD;
    else if (!strcmp(mode, "outscale")) id = M_OUTSCALE;
    else return 2;

    double best = 1e30, check = 0.0, elems = 1.0;
    /* outadd/outscale: plain C out-of-place loops (the semantic matrix_add /
     * matrix_scale have: read both operands, write a new buffer), timed here
     * so the in-place BLAS daxpy/dscal has an apples-to-apples partner. */
    int outop = (id == M_OUTADD || id == M_OUTSCALE);
    int vec = (id >= M_DDOT && id <= M_DNRM2) || outop;
    int lap = (id >= M_DGETRF);
    if (vec) {
        double *x = (double *)malloc((size_t)n * sizeof(double));
        double *y = (double *)malloc((size_t)n * sizeof(double));
        if (!x || !y) return 2;
        for (int i = 0; i < n; i++) {
            if (id == M_DASUM || id == M_DNRM2) x[i] = 0.5 + (i % 7) * 0.25;
            else x[i] = 1.25 - (i % 17) * 0.125;
            y[i] = 0.5 + (i % 5) * 0.125;
        }
        elems = (double)n;
        double *c = (double *)malloc((size_t)n * sizeof(double));
        if (!c) return 2;
        for (int i = 0; i < n; i++) c[i] = 0.0;
        for (int w = 0; w < 2; w++) {
            if (outop) {
                if (id == M_OUTADD) for (int i = 0; i < n; i++) c[i] = x[i] + 2.5 * y[i];
                else for (int i = 0; i < n; i++) c[i] = 1.0001 * x[i];
            }
            else if (id == M_DDOT) check = cblas_ddot(n, x, 1, y, 1);
            else if (id == M_DAXPY) cblas_daxpy(n, 2.5, x, 1, y, 1);
            else if (id == M_DSCAL) cblas_dscal(n, 1.0001, y, 1);
            else if (id == M_DASUM) check = cblas_dasum(n, x, 1);
            else if (id == M_DNRM2) check = cblas_dnrm2(n, x, 1);
        }
        for (int r = 0; r < reps; r++) {
            double t0 = wall_s();
            if (outop) {
                if (id == M_OUTADD) for (int i = 0; i < n; i++) c[i] = x[i] + 2.5 * y[i];
                else for (int i = 0; i < n; i++) c[i] = 1.0001 * x[i];
            }
            else if (id == M_DDOT) check = cblas_ddot(n, x, 1, y, 1);
            else if (id == M_DAXPY) cblas_daxpy(n, 2.5, x, 1, y, 1);
            else if (id == M_DSCAL) cblas_dscal(n, 1.0001, y, 1);
            else if (id == M_DASUM) check = cblas_dasum(n, x, 1);
            else if (id == M_DNRM2) check = cblas_dnrm2(n, x, 1);
            double dt = wall_s() - t0;
            if (dt < best) best = dt;
        }
        if (id == M_DAXPY || id == M_DSCAL) check = y[0];
        if (outop) check = c[0];
    } else {
        size_t nn = (size_t)n * n;
        double *A = (double *)malloc(nn * sizeof(double));
        double *B = (double *)malloc(nn * sizeof(double));
        double *C = (double *)malloc(nn * sizeof(double));
        double *x = (double *)malloc((size_t)n * sizeof(double));
        double *y = (double *)malloc((size_t)n * sizeof(double));
        lapack_int *ipiv = (lapack_int *)malloc((size_t)n * sizeof(lapack_int));
        if (!A || !B || !C || !x || !y || !ipiv) return 2;
        for (int i = 0; i < n; i++) {
            x[i] = 1.25 - (i % 17) * 0.125;
            for (int j = 0; j < n; j++) {
                double va = ((i * 7 + j * 3) % 11) * 0.25 - 1.0;
                if (i == j) va += 500.0;
                A[(size_t)i * n + j] = va;
                B[(size_t)i * n + j] = (id == M_GEMM) ? (((i + j) % 7) * 0.5 + 1.0) : va;
            }
        }
        memset(C, 0, nn * sizeof(double));
        memset(y, 0, (size_t)n * sizeof(double));
        elems = (id == M_GEMM || lap) ? (double)n * n * n : (double)n * n;
        for (int w = 0; w < 2; w++) {
            if (id == M_GEMM)
                cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, n, n, n, 1.0, A, n, B, n, 0.0, C, n);
            else if (id == M_GEMV)
                cblas_dgemv(CblasRowMajor, CblasNoTrans, n, n, 1.0, A, n, x, 1, 0.0, y, 1);
            else {
                memcpy(C, A, nn * sizeof(double));
                LAPACKE_dgetrf(LAPACK_ROW_MAJOR, n, n, C, n, ipiv);
                if (id == M_DGETRI) LAPACKE_dgetri(LAPACK_ROW_MAJOR, n, C, n, ipiv);
            }
        }
        for (int r = 0; r < reps; r++) {
            double t0 = wall_s();
            if (id == M_GEMM)
                cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, n, n, n, 1.0, A, n, B, n, 0.0, C, n);
            else if (id == M_GEMV)
                cblas_dgemv(CblasRowMajor, CblasNoTrans, n, n, 1.0, A, n, x, 1, 0.0, y, 1);
            else {
                memcpy(C, A, nn * sizeof(double));
                LAPACKE_dgetrf(LAPACK_ROW_MAJOR, n, n, C, n, ipiv);
                if (id == M_DGETRI) LAPACKE_dgetri(LAPACK_ROW_MAJOR, n, C, n, ipiv);
            }
            double dt = wall_s() - t0;
            if (dt < best) best = dt;
        }
        check = (id == M_GEMV) ? y[0] : C[0];
    }
    printf("%.9f %.9f\n", best * 1e9 / elems, check);
    return 0;
}
'''

MAT_FILL = """function fillm(n)
{
    let m = matrix_identity(n)
    let i = 0
    while (i < n)
    {
        let j = 0
        while (j < n)
        {
            set m[i * n + j] = ((i * 7 + j * 3) % 11) * 0.25 - 1.0
            set j = j + 1
        }
        set i = i + 1
    }
    let k = 0
    while (k < n)
    {
        set m[k * n + k] = m[k * n + k] + 500.0
        set k = k + 1
    }
    return m
}
"""

MAT_RESULT_COS = """#%math = float64
@EXTRA@""" + MAT_FILL + """function bench(n, reps)
{
    let A = fillm(n)
    let B = fillm(n)
    let W = @CALL@
    let best = 0.0
    let r = 0
    while (r < reps)
    {
        let t0 = cpu_cycles()
        let C = @CALL@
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
    return best / @DIV@
}
var cpo = bench(@N@, @REPS@)
print(cpo)
"""

MAT_SCALAR_COS = """#%math = float64
@EXTRA@""" + MAT_FILL + """function bench(n, reps)
{
    let A = fillm(n)
    let w = @CALL@
    let acc = 0.0
    let best = 0.0
    let r = 0
    while (r < reps)
    {
        let t0 = cpu_cycles()
        let v = @CALL@
        let t1 = cpu_cycles()
        set acc = acc + v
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
    print(w + acc)
    return best / @DIV@
}
var cpo = bench(@N@, @REPS@)
print(cpo)
"""

VEC_COS = """#%math = float64
@EXTRA@function fill(n, seed)
{
    let a = array_fill(n, 0.0)
    let i = 0
    while (i < n)
    {
        set a[i] = ((i * 3 + seed) % 7) * 0.5 + 1.0
        set i = i + 1
    }
    return a
}
function bench(n, reps)
{
    let a = fill(n, 1)
    let b = fill(n, 2)
    let w = @CALL@
    let acc = 0.0
    let best = 0.0
    let r = 0
    while (r < reps)
    {
        let t0 = cpu_cycles()
        let v = @CALL@
        let t1 = cpu_cycles()
        set acc = acc + v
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
    print(w + acc)
    return best / @N@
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
    raise SystemExit("bench_vs_openblas_ext: gcc not found")


def _find_openblas(arg: str | None) -> Path:
    cands = [arg, os.environ.get("OPENBLAS_DIR"), r"D:\ASM\openblas"]
    for c in cands:
        if not c:
            continue
        p = Path(c)
        if (p / "include" / "cblas.h").is_file():
            return p
    raise SystemExit("bench_vs_openblas_ext: OpenBLAS dir not found (pass --openblas DIR)")


def _cosmic_run(cosmic: Path, tmp: Path, tsc_mhz: float, template: str, extra: str, n: int,
                reps: int, tag: str, call: str | None, div: str):
    src = tmp / f"{tag}.cos"
    text = template.replace("@EXTRA@", extra).replace("@DIV@", div)
    if call is not None:
        text = text.replace("@CALL@", call)
    text = text.replace("@N@", str(n)).replace("@REPS@", str(reps))
    src.write_text(text, encoding="utf-8")
    exe = tmp / (tag + (".exe" if sys.platform == "win32" else ""))
    r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
    if r.returncode != 0:
        raise RuntimeError(f"AOT build failed ({tag}):\n{r.stderr.decode('utf-8', 'replace')}")
    r = _run([exe])
    if r.returncode != 0:
        raise RuntimeError(f"run failed ({tag}):\n{r.stderr.decode('utf-8', 'replace')}")
    lines = r.stdout.decode().strip().splitlines()
    return float(lines[-1]) / tsc_mhz * 1000.0, lines[0]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--openblas", default=None)
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--gemm-sizes", default="2048")
    ap.add_argument("--gemv-sizes", default="1024,2048")
    ap.add_argument("--vec-size", type=int, default=1048576)
    ap.add_argument("--mat-size", type=int, default=1024)
    ap.add_argument("--lapack-sizes", default="64,128,256")
    ap.add_argument("--sections", default="gemm,gemv,vec,mat,lapack")
    ap.add_argument("--gcc-ref", action="store_true",
                    help="also time gcc -O3 out-of-place add/scale loops next to "
                         "daxpy/dscal (the in-place BLAS ops) so the Cosmic "
                         "out-of-place matrix_add/matrix_scale have a fair partner")
    ap.add_argument("--no-reassoc", dest="reassoc_fma", action="store_false",
                    help="compile the Cosmic sources without #%%reassoc (strict scalar reductions)")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    ob = _find_openblas(args.openblas)
    gcc = _gcc()
    sections = [s for s in args.sections.split(",") if s]
    results: dict = {}

    with tempfile.TemporaryDirectory(prefix="bench_vs_openblas_ext_") as td:
        tmp = Path(td)
        tsc_mhz = b22.calibrate_tsc(cosmic, tmp)

        (tmp / "harness.c").write_text(EXT_HARNESS_C, encoding="utf-8")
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
        harness_o3 = tmp / ("harness_o3.exe" if os.name == "nt" else "harness_o3")
        r = _run([gcc, "-O3", "-I", ob / "include", tmp / "harness.c", imp, "-o", harness_o3])
        if r.returncode != 0:
            print("harness build failed:\n" + r.stderr.decode("utf-8", "replace"), file=sys.stderr)
            return 1
        for dll in (ob / "bin").glob("*.dll"):
            shutil.copy2(dll, tmp / dll.name)

        env_all = dict(os.environ)
        env_all.pop("OPENBLAS_NUM_THREADS", None)
        env_1 = dict(env_all)
        env_1["OPENBLAS_NUM_THREADS"] = "1"

        def ob_once(mode, n, env):
            exe = harness_o3 if mode.startswith("out") else harness
            r = _run([exe, mode, str(n), str(args.reps)], cwd=tmp, env=env)
            if r.returncode != 0:
                raise RuntimeError(r.stderr.decode("utf-8", "replace"))
            return float(r.stdout.decode().split()[0])

        def row(name, ob_ns, cos_ns, ob_auto_ns=None, gcc_ns=None):
            ratio = ob_ns / cos_ns if cos_ns > 0 else float("nan")
            entry = {"openblas": ob_ns, "cosmic": cos_ns, "ratio": ratio}
            if gcc_ns is not None:
                entry["gcc_out_of_place"] = gcc_ns
                entry["ratio_gcc"] = gcc_ns / cos_ns if cos_ns > 0 else float("nan")
            if ob_auto_ns is not None:
                entry["openblas_auto"] = ob_auto_ns
                entry["ratio_auto"] = ob_auto_ns / cos_ns if cos_ns > 0 else float("nan")
                results[name] = entry
                print(f"{name:<30}{ob_ns:>12.5f}{ob_auto_ns:>12.5f}{cos_ns:>12.5f}"
                      f"{ratio:>10.2f}x{entry['ratio_auto']:>10.2f}x", flush=True)
                return
            results[name] = entry
            if gcc_ns is not None:
                print(f"{name:<30}{ob_ns:>12.5f}{cos_ns:>12.5f}{ratio:>10.2f}x"
                      f"   gcc_out={gcc_ns:.5f} (gcc/cosmic {entry['ratio_gcc']:.2f}x)", flush=True)
            else:
                print(f"{name:<30}{ob_ns:>12.5f}{cos_ns:>12.5f}{ratio:>10.2f}x", flush=True)

        def gemm_like(kind, sizes):
            for n in sizes:
                rowd = {}
                for _ in range(args.rounds):
                    rowd["ob_1t"] = min(rowd.get("ob_1t", 1e30), ob_once(kind, n, env_1))
                    rowd["ob_auto"] = min(rowd.get("ob_auto", 1e30), ob_once(kind, n, env_all))
                    div = str(n ** 3 if kind == "dgemm" else n * n)
                    c1, _ = _cosmic_run(cosmic, tmp, tsc_mhz, GEMM_LIKE_COS[kind], "#%fma = on\n#%threads = 1\n",
                                        n, args.reps, f"{kind}_{n}_1", None, div)
                    ca, _ = _cosmic_run(cosmic, tmp, tsc_mhz, GEMM_LIKE_COS[kind], "#%fma = on\n",
                                        n, args.reps, f"{kind}_{n}_auto", None, div)
                    rowd["cos_1t"] = min(rowd.get("cos_1t", 1e30), c1)
                    rowd["cos_auto"] = min(rowd.get("cos_auto", 1e30), ca)
                for th in ("1t", "auto"):
                    row(f"{kind} {n} {th}", rowd[f"ob_{th}"], rowd[f"cos_{th}"])

        if "gemm" in sections:
            print("== DGEMM (ns/op) ==", flush=True)
            gemm_like("dgemm", [int(x) for x in args.gemm_sizes.split(",") if x])
        if "gemv" in sections:
            print("== DGEMV (ns/op) ==", flush=True)
            gemm_like("dgemv", [int(x) for x in args.gemv_sizes.split(",") if x])

        # v23.5: the vector/lapack builtins take their SIMD paths under the
        # #%reassoc (multi-accumulator reductions) and #%fma (fused updates /
        # dot) opt-ins; without them the strict scalar order is kept.
        fast = "#%reassoc = on\n#%fma = on\n" if args.reassoc_fma else "#%fma = on\n"

        if "vec" in sections:
            print(f"== level-1 BLAS, n={args.vec_size} (ns/elem) ==", flush=True)
            n = args.vec_size
            for mode, call in (("ddot", "dot(a, b)"), ("dasum", "array_sum(a)")):
                obv = 1e30
                cov = 1e30
                for _ in range(args.rounds):
                    obv = min(obv, ob_once(mode, n, env_1))
                    c, _ = _cosmic_run(cosmic, tmp, tsc_mhz, VEC_COS, fast,
                                       n, args.reps, f"{mode}_{n}", call, str(n))
                    cov = min(cov, c)
                row(f"{mode} {n}", obv, cov)

        if "mat" in sections:
            print(f"== elementwise matrix ops, {args.mat_size}x{args.mat_size} (ns/elem) ==", flush=True)
            n = args.mat_size
            nelem = n * n
            for mode, template, call, div in (
                    ("daxpy", MAT_RESULT_COS, "matrix_add(A, B)", str(nelem)),
                    ("dscal", MAT_RESULT_COS, "matrix_scale(A, 1.0001)", str(nelem)),
                    ("dnrm2", MAT_SCALAR_COS, 'matrix_norm(A, "fro")', str(nelem))):
                obv = 1e30
                cov = 1e30
                for _ in range(args.rounds):
                    obv = min(obv, ob_once(mode, nelem, env_1))
                    c, _ = _cosmic_run(cosmic, tmp, tsc_mhz, template, fast,
                                       n, args.reps, f"{mode}_{n}", call, div)
                    cov = min(cov, c)
                label = {"daxpy": "matrix_add", "dscal": "matrix_scale", "dnrm2": "matrix_norm"}[mode]
                gv = 1e30
                if args.gcc_ref and mode in ("daxpy", "dscal"):
                    omode = "outadd" if mode == "daxpy" else "outscale"
                    for _ in range(args.rounds):
                        gv = min(gv, ob_once(omode, nelem, env_1))
                row(f"{mode} vs {label}", obv, cov,
                    gcc_ns=(gv if gv < 1e29 else None))

        if "lapack" in sections:
            print("== LAPACK det/inverse (ns/op, per n^3) ==", flush=True)
            print(f"{'':<30}{'openblas_1t':>12}{'openblas_auto':>14}{'cosmic':>12}"
                  f"{'ratio_1t':>11}{'ratio_auto':>12}", flush=True)
            for n in [int(x) for x in args.lapack_sizes.split(",") if x]:
                div = str(n ** 3)
                for mode, call in (("dgetrf", "matrix_det(A)"), ("dgetri", "matrix_inverse(A)")):
                    obv = 1e30
                    oba = 1e30
                    cov = 1e30
                    for _ in range(args.rounds):
                        obv = min(obv, ob_once(mode, n, env_1))
                        oba = min(oba, ob_once(mode, n, env_all))
                        c, _ = _cosmic_run(cosmic, tmp, tsc_mhz,
                                           MAT_SCALAR_COS if mode == "dgetrf" else MAT_RESULT_COS,
                                           fast, n, args.reps, f"{mode}_{n}", call, div)
                        cov = min(cov, c)
                    label = "matrix_det" if mode == "dgetrf" else "matrix_inverse"
                    row(f"{mode} vs {label} {n}", obv, cov, ob_auto_ns=oba)

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "results": results}, indent=2))
    return 0


GEMM_LIKE_COS = {
    "dgemm": """#%math = float64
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
function bench(n, reps)
{
    let A = fill(n)
    let B = fill(n)
    let W = matrix_mul(A, B)
    let best = 0.0
    let r = 0
    while (r < reps)
    {
        let t0 = cpu_cycles()
        let C = matrix_mul(A, B)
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
    print(matrix_at(W, 0, 0))
    return best / @DIV@
}
var cpo = bench(@N@, @REPS@)
print(cpo)
""",
    "dgemv": """#%math = float64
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
    return best / @DIV@
}
var cpo = bench(@N@, @REPS@)
print(cpo)
""",
}


if __name__ == "__main__":
    raise SystemExit(main())
