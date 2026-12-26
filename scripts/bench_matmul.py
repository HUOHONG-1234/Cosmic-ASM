#!/usr/bin/env python3
"""v22.5: focused matrix_mul micro-benchmark.

Measures the 4x8 AVX2 blocked kernel through the language builtin
matrix_mul (not a C harness), built AOT with --x64 -O2 and timed best-of
--reps inside the process with cpu_cycles():

  * steady-state ns/op for 256^3 / 512^3 (and 1024^3 with --sizes)
  * every thread setting: auto (calibrated), 1, 2, 4, 6
  * default strict IEEE and #%fma = on
  * tiny-call hand-off: 160^3 is just above the threading threshold
    (4.0e6 work units), so auto vs 1 thread shows the sync cost
  * cold first call (thread spawn + calibration + page faults)
  * NumPy reference at 1 and default threads (if importable)

Usage:
    python scripts/bench_matmul.py [--reps 5] [--sizes 256,512] [--json]
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_v22 as b22  # noqa: E402

MATMUL_BENCH_COS = """#%math = float64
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
    return best / (n * n * n)
}
var cpo = bench(@N@, @REPS@)
print(cpo)
"""

NUMPY_BENCH = r"""
import os, sys, time
import numpy as np
n = int(sys.argv[1]); reps = int(sys.argv[2])
i = np.arange(n, dtype=np.float64)[:, None]
j = np.arange(n, dtype=np.float64)[None, :]
v = ((i + j) % 7) * 0.5 + 1.0
A = v.copy(); B = v.copy()
C = A @ B; C = A @ B
best = 1e30
for _ in range(reps):
    t0 = time.perf_counter_ns()
    C = A @ B
    dt = time.perf_counter_ns() - t0
    if dt < best:
        best = dt
print("%.9f %.9f" % (best / (n * n * n), float(C[0, 0])))
"""


def _run(cmd, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT, env=env)


def _cosmic_bench(cosmic, tmp, tsc_mhz, extra, n, reps, tag, runs):
    src = tmp / f"{tag}.cos"
    src.write_text(MATMUL_BENCH_COS.replace("@EXTRA@", extra).replace("@N@", str(n))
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
        for ln in r.stderr.decode("utf-8", "replace").splitlines():
            if ln.startswith("mm:"):
                print(f"  {tag}: {ln}", flush=True)
        lines = r.stdout.decode().strip().splitlines()
        check = lines[0]
        cpo = float(lines[-1])
        ns = cpo / tsc_mhz * 1000.0
        if best is None or ns < best:
            best = ns
    return best, check


def _numpy_bench(py, n, reps, threads):
    env = dict(os.environ)
    if threads is not None:
        env["OPENBLAS_NUM_THREADS"] = str(threads)
        env["OMP_NUM_THREADS"] = str(threads)
        env["MKL_NUM_THREADS"] = str(threads)
    r = _run([py, "-c", NUMPY_BENCH, str(n), str(reps)], env=env)
    if r.returncode != 0:
        return None
    parts = r.stdout.decode().split()
    return float(parts[0])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=5, help="timed calls inside the process")
    ap.add_argument("--runs", type=int, default=3, help="process runs (best of)")
    ap.add_argument("--sizes", default="256,512")
    ap.add_argument("--threads", default="auto,1,2,4,6")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--numpy", action="store_true", default=None)
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2

    sizes = [int(x) for x in args.sizes.split(",") if x]
    thread_opts = [t.strip() for t in args.threads.split(",") if t.strip()]
    want_numpy = True if args.numpy is None else args.numpy
    if _run([sys.executable, "-c", "import numpy"]).returncode != 0:
        want_numpy = False

    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_matmul_") as td:
        tmp = Path(td)
        tsc_mhz = b22.calibrate_tsc(cosmic, tmp)
        for n in sizes:
            for variant, extra in (("default", ""), ("fma", "#%fma = on\n")):
                for th in thread_opts:
                    ex = extra + ("" if th == "auto" else f"#%threads = {th}\n")
                    tag = f"mm_{n}_{variant}_{th}"
                    ns, check = _cosmic_bench(cosmic, tmp, tsc_mhz, ex, n, args.reps, tag, args.runs)
                    results[f"{n}|{variant}|{th}"] = {"ns_op": ns, "check": check}
                    print(f"cosmic n={n:<5} {variant:<8} threads={th:<5} {ns:.4f} ns/op  "
                          f"({2.0 * n * n * n / ns:.1f} GFLOP/s)", flush=True)
            if want_numpy:
                for th in (1, None):
                    ns = _numpy_bench(sys.executable, n, args.reps, th)
                    if ns is None:
                        continue
                    label = "1" if th == 1 else "all"
                    results[f"{n}|numpy|{label}"] = {"ns_op": ns}
                    print(f"numpy  n={n:<5} threads={label:<5} {ns:.4f} ns/op  "
                          f"({2.0 * n * n * n / ns:.1f} GFLOP/s)", flush=True)

        tiny = 160  # 160^3 = 4.096e6, just above the 4.0e6 threading threshold
        tiny_res = {}
        for th, ex in (("auto", ""), ("1", "#%threads = 1\n")):
            ns, _ = _cosmic_bench(cosmic, tmp, tsc_mhz, ex, tiny, args.reps, f"tiny_{th}", args.runs)
            tiny_res[th] = ns
            print(f"tiny   n={tiny:<5} threads={th:<5} {ns:.4f} ns/op  "
                  f"({ns * tiny * tiny * tiny / 1e3:.1f} us/call)", flush=True)
        if "auto" in tiny_res and "1" in tiny_res:
            print(f"tiny   auto/1-thread = {tiny_res['auto'] / tiny_res['1']:.3f}x", flush=True)

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "results": results, "tiny": tiny_res}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
