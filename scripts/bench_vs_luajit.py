#!/usr/bin/env python3
"""v22.1: benchmark the Cosmic ASM numeric kernels against LuaJIT (2.1 x64).

Runs the same eight kernels as scripts/bench_v22.py on LuaJIT (FFI arrays) and
on Cosmic ASM (JIT, default IEEE vs #%fma/#%reassoc opt-in), then reports
ns/op plus core cycles/op (calibrated TSC and core/TSC ratio).

Usage:
    python scripts/bench_vs_luajit.py [--reps N] [--luajit PATH] [--json]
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
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_v22 as b22  # noqa: E402
import bench_roofline as roof  # noqa: E402

LUA_SCRIPT = r"""
local ffi = require("ffi")
local bit = require("bit")
local mode = arg[1]
local N = 65536

ffi.cdef[[
int QueryPerformanceCounter(long long *lpPerformanceCount);
int QueryPerformanceFrequency(long long *lpFrequency);
]]
local qpf = ffi.new("long long[1]")
local qpc = ffi.new("long long[1]")
local have_qpc = ffi.C.QueryPerformanceFrequency(qpf) ~= 0 and qpf[0] > 0
local freq = have_qpc and tonumber(qpf[0]) or 1
local function now_sec()
  if have_qpc then
    ffi.C.QueryPerformanceCounter(qpc)
    return tonumber(qpc[0]) / freq
  end
  return os.clock()
end

local function bench(fn, reps)
  for i = 1, 2 do fn() end
  local best = 1e30
  for i = 1, reps do
    local t0 = now_sec()
    fn()
    local dt = now_sec() - t0
    if dt < best then best = dt end
  end
  return best
end

local a = ffi.new("double[?]", N)
for i = 0, N - 1 do a[i] = (i + 1) * 0.5 end
local dst = ffi.new("double[?]", N)
local f = ffi.new("float[?]", N)
for i = 0, N - 1 do f[i] = (i + 1) * 0.5 end

local sec, elems
if mode == "scalar_f64" then
  local iters = 20000000
  local function spin(n)
    local x = 1.0
    for i = 0, n - 1 do x = x * 1.0000001 + 0.0000001 end
    return x
  end
  sec = bench(function() return spin(iters) end, 3)
  elems = iters
elseif mode == "sum_f64" then
  local reps = 400
  local function kernel()
    local s = 0.0
    for r = 0, reps - 1 do
      for i = 0, N - 1 do s = s + a[i] end
    end
    return s
  end
  sec = bench(kernel, 3)
  elems = N * reps
elseif mode == "dot_f64" then
  local reps = 400
  local function kernel()
    local s = 0.0
    for r = 0, reps - 1 do
      for i = 0, N - 1 do s = s + a[i] * 1.5 end
    end
    return s
  end
  sec = bench(kernel, 3)
  elems = N * reps
elseif mode == "sum_f32" then
  local reps = 400
  local function kernel()
    local s = 0.0
    for r = 0, reps - 1 do
      for i = 0, N - 1 do s = s + f[i] end
    end
    return s
  end
  sec = bench(kernel, 3)
  elems = N * reps
elseif mode == "map_f64" then
  local reps = 400
  local function kernel()
    for r = 0, reps - 1 do
      for i = 0, N - 1 do dst[i] = a[i] * 1.5 + 0.25 end
    end
  end
  sec = bench(kernel, 3)
  elems = N * reps
elseif mode == "branch_f64" then
  local iters = 20000000
  local function kernel(n)
    local s = 0
    for i = 0, n - 1 do
      if bit.band(i, 3) == 0 then s = s + i else s = s + 1 end
    end
    return s
  end
  sec = bench(function() return kernel(iters) end, 3)
  elems = iters
elseif mode == "call_f64" then
  local iters = 20000000
  local function leaf(x, y) return x * 1.0000001 + y end
  local function kernel(n)
    local s = 1.0
    for i = 0, n - 1 do s = leaf(s, 0.0000001) end
    return s
  end
  sec = bench(function() return kernel(iters) end, 3)
  elems = iters
elseif mode == "matmul_f64" then
  local n = 256
  local A = ffi.new("double[?]", n * n)
  local B = ffi.new("double[?]", n * n)
  local C = ffi.new("double[?]", n * n)
  for i = 0, n - 1 do
    for j = 0, n - 1 do
      local v = ((i + j) % 7) * 0.5 + 1.0
      A[i * n + j] = v
      B[i * n + j] = v
    end
  end
  local function run()
    for i = 0, n - 1 do
      for j = 0, n - 1 do
        local s = 0.0
        for k = 0, n - 1 do s = s + A[i * n + k] * B[k * n + j] end
        C[i * n + j] = s
      end
    end
  end
  sec = bench(run, 2)
  elems = n * n * n
else
  io.stderr:write("unknown mode: " .. tostring(mode) .. "\n")
  os.exit(2)
end
print(string.format("%.9f", sec * 1e9 / elems))
"""

KERNELS = [
    ("scalar_f64", "scalar_f64"),
    ("sum_f64", "sum_f64"),
    ("dot_f64", "dot_f64"),
    ("sum_f32", "sum_f32"),
    ("map_f64", "map_f64"),
    ("branch_f64", "branch_f64"),
    ("call_f64", "call_f64"),
    ("matmul_f64", "matmul_f64"),
]


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def _best_wall_ms(cmd, reps, cwd):
    """Best-of-N wall time of a whole process (startup + exit), in ms."""
    best = None
    for _ in range(reps):
        t0 = time.perf_counter()
        r = _run(cmd, cwd)
        dt = (time.perf_counter() - t0) * 1e3
        if r.returncode != 0:
            return None
        if best is None or dt < best:
            best = dt
    return best


def startup_report(luajit, cosmic, tmp, reps=9):
    """Empty-program startup cost and binary size: the part of the comparison
    that the numeric kernels do not cover."""
    lua = tmp / "hello.lua"
    lua.write_text('print("hello")\n', encoding="utf-8")
    cos = tmp / "hello.cos"
    cos.write_text('print("hello")\n', encoding="utf-8")
    exe = tmp / ("hello.exe" if sys.platform == "win32" else "hello")
    r = _run([cosmic, "build", cos, "--x64", "-O2", "-q", "-o", exe], tmp)
    if r.returncode != 0:
        return None
    return {
        "reps": reps,
        "luajit_ms": _best_wall_ms([luajit, lua], reps, tmp),
        "cosmic_run_ms": _best_wall_ms([cosmic, "run", cos, "--no-cache",
                                        "--jit-threshold", "1", "-O2"], reps, tmp),
        "cosmic_aot_ms": _best_wall_ms([exe], reps, tmp),
        "luajit_bytes": Path(luajit).stat().st_size,
        "cosmic_aot_bytes": exe.stat().st_size,
    }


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
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--luajit", default=None, help="path to luajit(.exe); default: search PATH")
    ap.add_argument("--aot", action="store_true", help="also build and time AOT executables (--x64)")
    ap.add_argument("--no-startup", action="store_true",
                    help="skip the empty-program startup / binary-size section")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    luajit = args.luajit or shutil.which("luajit")
    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    if not luajit:
        out = {"skipped": True, "reason": "luajit not found (use --luajit PATH)"}
        if args.json:
            print(json.dumps(out, indent=2))
        else:
            print("bench_vs_luajit: luajit not found; pass --luajit <path> or add it to PATH")
        return 0

    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_vs_luajit_") as td:
        tmp = Path(td)
        lua_src = tmp / "kernels.lua"
        lua_src.write_text(LUA_SCRIPT, encoding="utf-8")
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0
        default_src = cosmic_sources("")
        optin_src = cosmic_sources("#%reassoc = on\n#%fma = on\n")

        for name, mode in KERNELS:
            r = _run([luajit, lua_src, mode])
            if r.returncode != 0:
                print(f"bench_vs_luajit: luajit failed on {mode}: "
                      f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                return 1
            lj_ns = float(r.stdout.decode().strip().splitlines()[-1])

            row = {"luajit_ns": lj_ns, "core_ghz": core_ghz}
            for label, text in (("jit_ns", default_src[name]), ("optin_ns", optin_src[name])):
                src = tmp / f"{name}_{label}.cos"
                src.write_text(text, encoding="utf-8")
                ns, _ = b22._cosmic_measure(
                    [cosmic, "run", src, "--no-cache", "--jit-threshold", "1", "-O2"],
                    args.reps, tmp, cosmic)
                row[label] = ns
                if args.aot:
                    exe = tmp / f"{name}_{label}.exe"
                    r = _run([cosmic, "build", src, "--x64", "-O2", "-q", "-o", exe])
                    if r.returncode != 0:
                        print(f"bench_vs_luajit: AOT build failed for {name} ({label}): "
                              f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                        return 1
                    ans, _ = b22._cosmic_measure([exe], args.reps, tmp, cosmic)
                    row[label.replace("_ns", "_aot_ns")] = ans
            results[name] = row

        startup = None if args.no_startup else startup_report(luajit, cosmic, tmp)

    if args.json:
        print(json.dumps({"tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results, "startup": startup}, indent=2))
        return 0

    print(f"tsc={tsc_mhz:.1f} MHz  core/tsc={core_per_tsc:.3f}  core={core_ghz:.2f} GHz")
    keys = [("jit_ns", "jit"), ("optin_ns", "opt")]
    if args.aot:
        keys += [("jit_aot_ns", "aot"), ("optin_aot_ns", "aot+opt")]
    print("ns/op:")
    print(f"{'kernel':<11} {'lua':>9}" + "".join(f"{lbl:>10}" for _, lbl in keys) +
          "".join(f"{lbl + '/lua':>10}" for _, lbl in keys))
    for name, row in results.items():
        lj = row["luajit_ns"]
        print(f"{name:<11} {lj:>9.3f}" + "".join(f"{row[k]:>10.3f}" for k, _ in keys) +
              "".join(f"{row[k] / lj:>9.2f}x" for k, _ in keys))
    print("core cycles/op:")
    print(f"{'kernel':<11} {'lua':>9}" + "".join(f"{lbl:>10}" for _, lbl in keys))
    for name, row in results.items():
        print(f"{name:<11} {row['luajit_ns'] * core_ghz:>9.2f}" +
              "".join(f"{row[k] * core_ghz:>10.2f}" for k, _ in keys))
    if startup:
        print(f"empty-program startup, best of {startup['reps']} (ms): "
              f"luajit={startup['luajit_ms']:.1f}  "
              f"cosmic run={startup['cosmic_run_ms']:.1f}  "
              f"cosmic AOT={startup['cosmic_aot_ms']:.1f}")
        print(f"binary size (bytes): luajit={startup['luajit_bytes']}  "
              f"cosmic AOT hello={startup['cosmic_aot_bytes']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
