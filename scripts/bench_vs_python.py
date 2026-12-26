#!/usr/bin/env python3
"""v22.2: benchmark the Cosmic ASM numeric kernels against CPython and NumPy.

Runs the same eight kernels as scripts/bench_v22.py in two Python flavours:

  * stdlib  - plain Python loops over lists/floats (CPython bytecode),
  * numpy   - idiomatic vectorised NumPy (BLAS-backed matmul; the scalar
              recurrence and the leaf-call kernels have no vector form and are
              reported as n/a),
  * numpy_strict - v22.5: the same kernels under Cosmic's default strict
              IEEE contract.  NumPy's sum()/dot sum pairwise, so the strict
              column accumulates sequentially with np.add.accumulate(out=...)
              (bit-identical to a scalar C loop).  map/branch/call have no
              reduction order and mirror the numpy column.  matmul has no
              strict-order NumPy form (BLAS accumulates blocked with FMA), so
              it is n/a in this column and judged against numpy (our
              #%reassoc + #%fma builds are the same-semantics pair).

Stdlib kernels use smaller trip counts than the C/Cosmic kernels (still
normalised to ns/op) so the run finishes in seconds.  Timed with
time.perf_counter_ns, best of --reps.

Usage:
    python scripts/bench_vs_python.py [--reps N] [--aot] [--json] [--gate]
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

PY_KERNELS = r'''
import sys
import time

MODE = sys.argv[1] if len(sys.argv) > 1 else "stdlib"
REPS = int(sys.argv[2]) if len(sys.argv) > 2 else 3

N = 65536
REPS40 = 40
BRANCH_ITERS = 20000000
SCALAR_ITERS = 2000000          # 20M would take minutes in CPython bytecode
STDLIB_SUM_REPS = 8             # ditto: 40 x 65536 pure-Python iterations is slow
STDLIB_MATN = 128
ELEMS = {}


def now_ns() -> int:
    return time.perf_counter_ns()


if MODE == "numpy":
    import numpy as np

    _idx = np.arange(1, N + 1, dtype=np.float64)
    a = _idx * 0.5
    dst = a.copy()
    fa = a.astype(np.float32)
    _v = ((np.arange(256)[:, None] + np.arange(256)[None, :]) % 7) * 0.5 + 1.0
    MA = _v.copy()
    MB = _v.copy()

    def kernel_sum():
        s = 0.0
        for _ in range(REPS40):
            s = s + a.sum()
        return float(s)

    def kernel_dot():
        s = 0.0
        for _ in range(REPS40):
            s = s + (a * 1.5).sum()
        return float(s)

    def kernel_sum_f32():
        s = 0.0
        for _ in range(REPS40):
            s = s + float(fa.sum())
        return s

    def kernel_map():
        d = dst.copy()
        for _ in range(REPS40):
            d = d * 1.5 + 0.25
        return float(d.sum())

    def kernel_branch():
        i = np.arange(BRANCH_ITERS, dtype=np.int64)
        return float(np.where((i & 3) == 0, i, 1).sum())

    def kernel_matmul():
        mc = MA @ MB
        return float(mc[0, 0])

    _acc64 = np.empty_like(a)
    _acc32 = np.empty_like(fa)
    _prod = np.empty_like(a)

    def kernel_sum_strict():
        s = 0.0
        for _ in range(REPS40):
            s = float(np.add.accumulate(a, out=_acc64)[-1])
        return s

    def kernel_dot_strict():
        s = 0.0
        for _ in range(REPS40):
            np.multiply(a, 1.5, out=_prod)
            s = float(np.add.accumulate(_prod, out=_acc64)[-1])
        return s

    def kernel_sum_f32_strict():
        s = 0.0
        for _ in range(REPS40):
            s = float(np.add.accumulate(fa, out=_acc32)[-1])
        return s

    ELEMS = {
        "sum_f64": float(N) * REPS40,
        "dot_f64": float(N) * REPS40,
        "sum_f32": float(N) * REPS40,
        "map_f64": float(N) * REPS40,
        "branch_f64": float(BRANCH_ITERS),
        "matmul_f64": 256.0 * 256 * 256,
    }
else:
    a = [(i + 1) * 0.5 for i in range(N)]
    dst = list(a)
    fa = list(a)
    _nv = 256

    MA = [0.0] * (_nv * _nv)
    MB = [0.0] * (_nv * _nv)
    for _i in range(_nv):
        for _j in range(_nv):
            _val = ((_i + _j) % 7) * 0.5 + 1.0
            MA[_i * _nv + _j] = _val
            MB[_i * _nv + _j] = _val

    def kernel_scalar():
        x = 1.0
        for _ in range(SCALAR_ITERS):
            x = x * 1.0000001 + 0.0000001
        return x

    def kernel_sum():
        s = 0.0
        for _ in range(STDLIB_SUM_REPS):
            for i in range(N):
                s = s + a[i]
        return s

    def kernel_dot():
        s = 0.0
        for _ in range(STDLIB_SUM_REPS):
            for i in range(N):
                s = s + a[i] * 1.5
        return s

    def kernel_sum_f32():
        s = 0.0
        for _ in range(STDLIB_SUM_REPS):
            for i in range(N):
                s = s + fa[i]
        return s

    def kernel_map():
        d = list(dst)
        for _ in range(STDLIB_SUM_REPS):
            for i in range(N):
                d[i] = d[i] * 1.5 + 0.25
        t = 0.0
        for i in range(N):
            t += d[i]
        return t

    def kernel_branch():
        s = 0
        for i in range(SCALAR_ITERS):
            if (i & 3) == 0:
                s = s + i
            else:
                s = s + 1
        return float(s)

    def leaf(x, y):
        return x * 1.0000001 + y

    def kernel_call():
        s = 1.0
        for _ in range(SCALAR_ITERS):
            s = leaf(s, 0.0000001)
        return s

    def kernel_matmul():
        n = STDLIB_MATN
        mc = [0.0] * (n * n)
        for i in range(n):
            for j in range(n):
                s = 0.0
                for k in range(n):
                    s = s + MA[i * _nv + k] * MB[k * _nv + j]
                mc[i * n + j] = s
        return mc[0]

    ELEMS = {
        "scalar_f64": float(SCALAR_ITERS),
        "sum_f64": float(N) * STDLIB_SUM_REPS,
        "dot_f64": float(N) * STDLIB_SUM_REPS,
        "sum_f32": float(N) * STDLIB_SUM_REPS,
        "map_f64": float(N) * (STDLIB_SUM_REPS + 1),
        "branch_f64": float(SCALAR_ITERS),
        "call_f64": float(SCALAR_ITERS),
        "matmul_f64": float(STDLIB_MATN) ** 3,
    }


def bench(fn, reps):
    fn()
    fn()
    best = 1e30
    for _ in range(reps):
        t0 = now_ns()
        sink = fn()
        dt = now_ns() - t0
        if dt < best:
            best = dt
    return best, sink


def main():
    order = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
             "branch_f64", "call_f64", "matmul_f64"]
    fns = {
        "scalar_f64": globals().get("kernel_scalar"),
        "sum_f64": globals().get("kernel_sum"),
        "dot_f64": globals().get("kernel_dot"),
        "sum_f32": globals().get("kernel_sum_f32"),
        "map_f64": globals().get("kernel_map"),
        "branch_f64": globals().get("kernel_branch"),
        "call_f64": globals().get("kernel_call"),
        "matmul_f64": globals().get("kernel_matmul"),
    }
    for name in order:
        fn = fns[name]
        if fn is None:
            print("%s n/a 0" % name)
            continue
        ns, sink = bench(fn, REPS)
        print("%s %.9f %.9f" % (name, ns / ELEMS[name], sink))
    if MODE == "numpy":
        strict = (("sum_f64_strict", kernel_sum_strict),
                  ("dot_f64_strict", kernel_dot_strict),
                  ("sum_f32_strict", kernel_sum_f32_strict))
        for name, fn in strict:
            ns, sink = bench(fn, REPS)
            print("%s %.9f %.9f" % (name, ns / ELEMS[name[:-len("_strict")]], sink))


main()
'''

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def _run_py(py: str, script: Path, mode: str, reps: int, results: dict):
    r = _run([py, script, mode, str(reps)])
    if r.returncode != 0:
        print(f"python ({mode}) failed:\n{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
        raise SystemExit(1)
    for line in r.stdout.decode().splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[1] != "n/a":
            if parts[0].endswith("_strict"):
                base = parts[0][:-len("_strict")]
                if base in results:
                    results[base]["numpy_strict"] = float(parts[1])
            elif parts[0] in results:
                results[parts[0]][mode] = float(parts[1])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--aot", action="store_true", help="also build and time AOT executables (--x64)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--gate", action="store_true",
                    help="fail unless cosmic_optin <= numpy (default semantics) and "
                         "cosmic_jit <= numpy_strict (strict semantics)")
    ap.add_argument("--gate-ratio", type=float, default=1.0,
                    help="maximum allowed cosmic/opponent ratio for --gate")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2

    py_version = _run([args.python, "-c", "import sys; print(sys.version.split()[0])"])
    py_ver = py_version.stdout.decode().strip()
    np_ver = _run([args.python, "-c", "import numpy; print(numpy.__version__)"])
    np_ver = np_ver.stdout.decode().strip() if np_ver.returncode == 0 else "not installed"

    results = {name: {} for name in KERNEL_ORDER}
    with tempfile.TemporaryDirectory(prefix="bench_vs_py_") as td:
        tmp = Path(td)
        script = tmp / "kernels.py"
        script.write_text(PY_KERNELS, encoding="utf-8")
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        _run_py(args.python, script, "stdlib", args.reps, results)
        if np_ver != "not installed":
            _run_py(args.python, script, "numpy", args.reps, results)
            for _name in ("map_f64", "branch_f64", "call_f64"):
                if results[_name].get("numpy") is not None:
                    results[_name]["numpy_strict"] = results[_name]["numpy"]

        for label, extra in (("cosmic_jit", ""), ("cosmic_optin", "#%reassoc = on\n#%fma = on\n")):
            sources = {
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
        print(json.dumps({"python": py_ver, "numpy": np_ver, "tsc_mhz": tsc_mhz,
                          "core_per_tsc": core_per_tsc, "kernels": results}, indent=2))
        return 0

    cols = ["stdlib", "numpy", "numpy_strict", "cosmic_jit", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(f"CPython {py_ver}  numpy {np_ver}")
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
    print("speedups (python / cosmic, >1 means Cosmic is faster):")
    variants = [("jit", "cosmic_jit"), ("opt-in", "cosmic_optin")]
    if args.aot:
        variants.append(("aot+opt", "cosmic_optin_aot"))
    hdr = "".join(f"{v + '/' + g:>20}" for v, _ in variants for g in ("stdlib", "numpy", "numpy_strict"))
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in ("stdlib", "numpy", "numpy_strict"):
                py = row.get(g)
                cells += f"{py / row[key]:>19.1f}x" if py is not None else f"{'-':>20}"
        print(f"{name:<11}{cells}")

    if args.gate:
        limit = args.gate_ratio
        ok = True
        pairs = (("cosmic_optin", "numpy"), ("cosmic_jit", "numpy_strict"))
        if args.aot:
            pairs = pairs + (("cosmic_optin_aot", "numpy"),)
        print("gate (ratio <= %.3f):" % limit)
        for ckey, gkey in pairs:
            for name in KERNEL_ORDER:
                row = results[name]
                if row.get(ckey) is None or row.get(gkey) is None:
                    continue
                ratio = row[ckey] / row[gkey]
                passed = ratio <= limit
                ok = ok and passed
                print(f"  {name:<11} {ckey:<18} / {gkey:<12} = {ratio:5.3f}  "
                      f"{'PASS' if passed else 'FAIL'}")
        if not ok:
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
