#!/usr/bin/env python3
"""v22: optional benchmark vs LuaJIT (skips gracefully when luajit is absent).

Usage:
    python scripts/bench_vs_luajit.py [--reps N] [--json] [--optin]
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

SCALAR_LUA = r"""
local ffi = require("ffi")
local N = tonumber(arg[1]) or 20000000
local reps = tonumber(arg[2]) or 3
local function spin(n)
  local x = 1.0
  for i = 0, n - 1 do x = x * 1.0000001 + 0.0000001 end
  return x
end
spin(1000)
local best = 1e30
for r = 1, reps do
  local t0 = os.clock()
  local v = spin(N)
  local dt = os.clock() - t0
  if dt < best then best = dt end
end
print(best * 1e9 / N)
"""

ARRAY_LUA = r"""
local ffi = require("ffi")
local N = tonumber(arg[1]) or 65536
local reps = tonumber(arg[2]) or 40
local a = ffi.new("double[?]", N)
for i = 0, N - 1 do a[i] = (i + 1) * 0.5 end
local function kernel(a, n, reps)
  local s = 0.0
  for r = 0, reps - 1 do
    for i = 0, n - 1 do
      s = s + a[i]
    end
  end
  return s
end
kernel(a, N, 1)
local best = 1e30
for r = 1, 3 do
  local t0 = os.clock()
  kernel(a, N, reps)
  local dt = os.clock() - t0
  if dt < best then best = dt end
end
print(best * 1e9 / (N * reps))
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
if (mode === "scalar_f64") {
  const iters = 20000000;
  const sec = bench(() => { let x = 1.0; for (let i = 0; i < iters; i++) x = x * 1.0000001 + 0.0000001; return x; }, 3);
  console.log(JSON.stringify({ ns: sec * 1e9 / iters }));
} else {
  const a = new Float64Array(N);
  for (let i = 0; i < N; i++) a[i] = (i + 1) * 0.5;
  const reps = 40;
  const sec = bench(() => { let s = 0; for (let r = 0; r < reps; r++) for (let i = 0; i < N; i++) s += a[i]; return s; }, 3);
  console.log(JSON.stringify({ ns: sec * 1e9 / (N * reps) }));
}
"""


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--optin", action="store_true")
    args = ap.parse_args(argv)

    node = shutil.which("node")
    luajit = shutil.which("luajit")
    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    if not luajit:
        out = {"skipped": True, "reason": "luajit not found on PATH", "v8_available": bool(node)}
        if args.json:
            print(json.dumps(out, indent=2))
        else:
            print("bench_vs_luajit: luajit not found on PATH; skipped")
            print("target: numeric kernels <= 1.0x LuaJIT (about 0.5-1 ns/element for FFI arrays)")
        return 0

    results = {}
    with tempfile.TemporaryDirectory(prefix="bench_vs_luajit_") as td:
        tmp = Path(td)
        lua_scalar = tmp / "scalar.lua"; lua_scalar.write_text(SCALAR_LUA, encoding="utf-8")
        lua_array = tmp / "array.lua"; lua_array.write_text(ARRAY_LUA, encoding="utf-8")
        r1 = _run([luajit, lua_scalar, "20000000", "3"])
        r2 = _run([luajit, lua_array, str(1 << 16), "40"])
        if r1.returncode != 0 or r2.returncode != 0:
            print("bench_vs_luajit: luajit run failed:", r1.stderr.decode("utf-8", "replace"), r2.stderr.decode("utf-8", "replace"), file=sys.stderr)
            return 1
        results["scalar_f64"] = {"luajit": float(r1.stdout.decode().strip().splitlines()[-1])}
        results["sum_f64"] = {"luajit": float(r2.stdout.decode().strip().splitlines()[-1])}
        if node:
            rv1 = _run([node, "-e", NODE_SCRIPT, "scalar_f64"])
            rv2 = _run([node, "-e", NODE_SCRIPT, "sum_f64"])
            results["scalar_f64"]["v8"] = json.loads(rv1.stdout.decode().strip())["ns"]
            results["sum_f64"]["v8"] = json.loads(rv2.stdout.decode().strip())["ns"]

    print(json.dumps(results, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
