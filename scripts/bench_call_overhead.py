#!/usr/bin/env python3
"""v23.7: call-overhead microbenchmark — LuaJIT vs Cosmic (interp/JIT/AOT) vs gcc.

The eight kernels in bench_vs_luajit.py measure arithmetic.  This script measures
the cost of a *call* itself:

  loop_leaf  one identity leaf call per loop iteration (inlinable)
  two_level  mid(x) -> leaf(x) per iteration (two levels)
  rec        non-tail recursion  rec(n) = 1 + rec(n-1), depth 1 / 8 / 32
  tail       self tail recursion trec(n, acc), depth 32
  stmt       statement call whose result is discarded (leaf does real math)

Numbers are ns per call (one recursion level = one call) plus core cycles/call
from the calibrated TSC and the core/TSC ratio.  Cosmic is measured three ways:
the bytecode interpreter (--no-jit), the JIT (--jit-threshold 1 -O2) and the AOT
build (cosmic build --x64 -O2).  LuaJIT runs the same shapes with FFI-free Lua.

Usage:
    python scripts/bench_call_overhead.py [--luajit PATH] [--reps N] [--gcc] [--json]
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
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_v22 as b22  # noqa: E402
import bench_roofline as roof  # noqa: E402

LUA_SCRIPT = r"""
local mode, depth = arg[1], tonumber(arg[2] or "32")
local clock = os.clock
local N = 20000000

local function best_of(f, arg)
  f(1000)
  local best = math.huge
  for _ = 1, 3 do
    local t0 = clock()
    f(arg)
    local dt = clock() - t0
    if dt < best then best = dt end
  end
  return best
end

local ns
if mode == "loop_leaf" then
  local function leaf(x) return x end
  local function run(n) local s = 1.0 for i = 1, n do s = leaf(s) end return s end
  ns = best_of(run, N) * 1e9 / N
elseif mode == "two_level" then
  local function leaf(x) return x end
  local function mid(x) return leaf(x) end
  local function run(n) local s = 1.0 for i = 1, n do s = mid(s) end return s end
  ns = best_of(run, N) * 1e9 / N
elseif mode == "rec" then
  local function rec(n) if n <= 0 then return 0 end return 1 + rec(n - 1) end
  local m = math.floor(N / depth)
  local function run(m) local s = 0 for i = 1, m do s = s + rec(depth) end return s end
  ns = best_of(run, m) * 1e9 / (m * depth)
elseif mode == "tail" then
  local function trec(n, acc) if n <= 0 then return acc end return trec(n - 1, acc + 1) end
  local m = math.floor(N / depth)
  local function run(m) local s = 0 for i = 1, m do s = s + trec(depth, 0) end return s end
  ns = best_of(run, m) * 1e9 / (m * depth)
elseif mode == "stmt" then
  local function leaf(x) return x * 1.0000001 + 0.0000001 end
  local function run(n) local s = 1.0 for i = 1, n do leaf(s) end return s end
  ns = best_of(run, N) * 1e9 / N
else
  io.stderr:write("unknown mode: " .. tostring(mode) .. "\n")
  os.exit(2)
end
print(string.format("%.9f", ns))
"""

LOOP_LEAF_COS = """#%math = float64
function leaf(x)
{{
    return x
}}
function kernel(n)
{{
    let s = 1.0
    let i = 0
    while (i < n)
    {{
        set s = leaf(s)
        set i = i + 1
    }}
    return s
}}
var warm = kernel(1000)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({n})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {calls})
print((w1 - w0) / {calls})
print(r)
"""

TWO_LEVEL_COS = """#%math = float64
function leaf(x)
{{
    return x
}}
function mid(x)
{{
    return leaf(x)
}}
function kernel(n)
{{
    let s = 1.0
    let i = 0
    while (i < n)
    {{
        set s = mid(s)
        set i = i + 1
    }}
    return s
}}
var warm = kernel(1000)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({n})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {calls})
print((w1 - w0) / {calls})
print(r)
"""

REC_COS = """#%math = int64
function rec(n)
{{
    if (n <= 0)
    {{
        return 0
    }}
    return 1 + rec(n - 1)
}}
function kernel(m)
{{
    let s = 0
    let i = 0
    while (i < m)
    {{
        set s = s + rec({depth})
        set i = i + 1
    }}
    return s
}}
var warm = kernel(10)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({m})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {calls})
print((w1 - w0) / {calls})
print(r)
"""

TAIL_COS = """#%math = int64
function trec(n, acc)
{{
    if (n <= 0)
    {{
        return acc
    }}
    return trec(n - 1, acc + 1)
}}
function kernel(m)
{{
    let s = 0
    let i = 0
    while (i < m)
    {{
        set s = s + trec({depth}, 0)
        set i = i + 1
    }}
    return s
}}
var warm = kernel(10)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({m})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {calls})
print((w1 - w0) / {calls})
print(r)
"""

STMT_COS = """#%math = float64
function leaf(x)
{{
    return x * 1.0000001 + 0.0000001
}}
function kernel(n)
{{
    let s = 1.0
    let i = 0
    while (i < n)
    {{
        leaf(s)
        set i = i + 1
    }}
    return s
}}
var warm = kernel(1000)
var t0 = cpu_cycles()
var w0 = monotonic_ms()
var r = kernel({n})
var t1 = cpu_cycles()
var w1 = monotonic_ms()
print((t1 - t0) / {calls})
print((w1 - w0) / {calls})
print(r)
"""

GCC_SRC = r"""
#include <stdio.h>
#include <windows.h>

#define NI __attribute__((noinline))
#define BAR_D(x) __asm__ __volatile__("" : "+x"(x))
#define BAR_I(x) __asm__ __volatile__("" : "+r"(x))
NI double leaf_id(double x) { return x; }
NI double leaf_math(double x) { return x * 1.0000001 + 0.0000001; }
NI double mid(double x) { return leaf_id(x); }
NI long long rec(long long n) { return n <= 0 ? 0 : 1 + rec(n - 1); }
NI long long trec(long long n, long long acc) { return n <= 0 ? acc : trec(n - 1, acc + 1); }

static double wall(void) {
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
int main(void) {
    const long long N = 20000000;
    volatile long long Dv = 32;           /* keep the depth opaque so rec() is a real call */
    const long long D = Dv;
    for (int w = 0; w < 10; w++) {           /* warm */
        double s = 1.0; for (int i = 0; i < 1000; i++) { s = leaf_id(s); BAR_D(s); }
        long long r = 0; for (int i = 0; i < 10; i++) { r += rec(D); BAR_I(r); }
        (void)s; (void)r;
    }
    double res[5] = {0};
    for (int rep = 0; rep < 3; rep++) {
        double s, t;
        t = wall(); s = 1.0; for (long long i = 0; i < N; i++) { s = leaf_id(s); BAR_D(s); }
        res[0] += (wall() - t) * 1e9 / N; (void)s;
        t = wall(); s = 1.0; for (long long i = 0; i < N; i++) { s = mid(s); BAR_D(s); }
        res[1] += (wall() - t) * 1e9 / N; (void)s;
        long long r = 0;
        t = wall(); for (long long i = 0; i < N / D; i++) { long long d = Dv; r += rec(d); BAR_I(r); }
        res[2] += (wall() - t) * 1e9 / (double)((N / D) * D); (void)r;
        r = 0;
        t = wall(); for (long long i = 0; i < N / D; i++) { long long d = Dv; r += trec(d, 0); BAR_I(r); }
        res[3] += (wall() - t) * 1e9 / (double)((N / D) * D); (void)r;
        t = wall(); s = 1.0; for (long long i = 0; i < N; i++) { s = leaf_math(s); BAR_D(s); }
        res[4] += (wall() - t) * 1e9 / N; (void)s;
    }
    for (int i = 0; i < 5; i++) printf("%.9f\n", res[i] / 3.0);
    return 0;
}
"""

N = 20_000_000
REC_DEPTHS = (1, 8, 32)
TAIL_DEPTH = 32
# gcc reference prints five numbers: loop_leaf, two_level, rec(32), tail(32), stmt;
# its rec/tail are folded into loops (gcc's tail-recursion pass), so only the
# non-recursive shapes give a call-cost reference.
GCC_INDEX = {"loop_leaf": 0, "two_level": 1, "stmt": 4}

# (label, per-side templates, calls per run)
KERNELS = [
    ("loop_leaf", LOOP_LEAF_COS, lambda: N, lambda: N),
    ("two_level", TWO_LEVEL_COS, lambda: N, lambda: N),
] + [
    (f"rec_d{d}", REC_COS, lambda d=d: N // d, lambda d=d: (N // d) * d)
    for d in REC_DEPTHS
] + [
    (f"tail_d{TAIL_DEPTH}", TAIL_COS, lambda: N // TAIL_DEPTH, lambda: N),
    ("stmt", STMT_COS, lambda: N, lambda: N),
]


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def _luajit_ns(luajit: str, lua_src: Path, mode: str, depth: int) -> float:
    r = _run([luajit, lua_src, mode, str(depth)])
    if r.returncode != 0:
        raise RuntimeError(f"luajit failed on {mode}: {r.stderr.decode('utf-8', 'replace')}")
    return float(r.stdout.decode().strip().splitlines()[-1])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--luajit", default=None, help="path to luajit(.exe); default: search PATH")
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--gcc", action="store_true", help="also build and time a gcc -O2 reference")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    luajit = args.luajit or shutil.which("luajit")
    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    if not luajit:
        print("bench_call_overhead: luajit not found; pass --luajit <path>")
        return 0

    results: dict = {}
    with tempfile.TemporaryDirectory(prefix="bench_call_overhead_") as td:
        tmp = Path(td)
        lua_src = tmp / "calls.lua"
        lua_src.write_text(LUA_SCRIPT, encoding="utf-8")
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        gcc_res = None
        if args.gcc:
            gcc = shutil.which("gcc") or r"C:\Users\Admin\AppData\Local\GnuCOBOL\mingw64\bin\gcc.exe"
            cfile = tmp / "calls.c"
            cfile.write_text(GCC_SRC, encoding="utf-8")
            cexe = tmp / ("calls.exe" if sys.platform == "win32" else "calls")
            r = _run([gcc, "-O2", cfile, "-o", cexe])
            if r.returncode == 0:
                rr = _run([cexe])
                gcc_res = [float(x) for x in rr.stdout.decode().split()]

        for idx, (name, tpl, m_fn, calls_fn) in enumerate(KERNELS):
            depth = int(name.split("_d")[1]) if "_d" in name else TAIL_DEPTH
            mode = name.split("_d")[0] if "_d" in name else name
            row = {"luajit": _luajit_ns(luajit, lua_src, mode, depth), "core_ghz": core_ghz}
            if gcc_res is not None and name in GCC_INDEX:
                row["gcc"] = gcc_res[GCC_INDEX[name]]
            elif args.gcc:
                row["gcc"] = None
            m, calls = m_fn(), calls_fn()
            text = tpl.format(n=m, m=m, depth=depth, calls=calls)
            src = tmp / f"{name}.cos"
            src.write_text(text, encoding="utf-8")
            for label, cmd in (
                    ("interp", [cosmic, "run", src, "--no-cache", "--no-jit"]),
                    ("jit", [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"])):
                ns, _ = b22._cosmic_measure(cmd, args.reps, tmp, cosmic)
                row[label] = ns
            exe = tmp / (name + (".exe" if sys.platform == "win32" else ""))
            r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
            if r.returncode != 0:
                print(f"bench_call_overhead: AOT build failed for {name}:\n"
                      f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                return 1
            ns, _ = b22._cosmic_measure([exe], args.reps, tmp, cosmic)
            row["aot"] = ns
            results[name] = row

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results}, indent=2))
        return 0

    cols = ["luajit", "interp", "jit", "aot"] + (["gcc"] if args.gcc else [])
    print(f"tsc={tsc_mhz:.1f} MHz  core/tsc={core_per_tsc:.3f}  core={core_ghz:.2f} GHz")
    print("ns per call:")
    print(f"{'kernel':<11}" + "".join(f"{c:>10}" for c in cols))
    for name, row in results.items():
        print(f"{name:<11}" + "".join(
            f"{row[c]:>10.2f}" if row.get(c) is not None else f"{'-':>10}" for c in cols))
    print("core cycles per call:")
    print(f"{'kernel':<11}" + "".join(f"{c:>10}" for c in cols))
    for name, row in results.items():
        print(f"{name:<11}" + "".join(
            f"{row[c] * core_ghz:>10.2f}" if row.get(c) is not None else f"{'-':>10}" for c in cols))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
