#!/usr/bin/env python3
"""v22.5: benchmark the Cosmic ASM numeric kernels against .NET's RyuJIT (C#).

RyuJIT is the JIT of .NET 6/7/8/10/11 (clrjit.dll). C# on .NET is a
tiered-JIT runtime: the first calls of a method run Tier0 (quick JIT, minimal
optimisation) and Tier1 (optimised) is produced in the background after enough
calls (`.NET`'s call counting), with dynamic PGO on top. Two columns:

  ryujit_tiered  default runtime settings, 40 warm-up calls per kernel so the
                 Tier1 version has been installed before the timed reps
  ryujit_opt     DOTNET_TieredCompilation=0: every method is JIT-compiled
                 fully optimised the first time (no Tier0, no PGO input)

The eight kernels are the same as scripts/bench_v22.py (same arrays, trip
counts and normalisation), timed with Stopwatch.GetTimestamp() (QPC), best of
--reps after the warm-up calls. Cosmic is measured the same way as in
scripts/bench_vs_go.py.

Runs compiled for win-x64 with the .NET SDK.

Usage:
    python scripts/bench_vs_ryujit.py [--reps N] [--dotnet PATH] [--aot]
                                      [--warmups 40] [--json]
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_v22 as b22  # noqa: E402
import bench_roofline as roof  # noqa: E402

CSPROJ = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net11.0</TargetFramework>
    <Nullable>disable</Nullable>
    <ImplicitUsings>enable</ImplicitUsings>
    <Optimize>true</Optimize>
    <InvariantGlobalization>true</InvariantGlobalization>
    <TieredPGO>true</TieredPGO>
  </PropertyGroup>
</Project>
"""

PROGRAM_CS = r"""using System.Diagnostics;
using System.Runtime.CompilerServices;

static class Kernels
{
    const int N = 65536;
    const int MATN = 256;

    static readonly double[] a = new double[N];
    static readonly double[] dst = new double[N];
    static readonly float[] fa = new float[N];
    static readonly double[] ma = new double[MATN * MATN];
    static readonly double[] mb = new double[MATN * MATN];
    static readonly double[] mc = new double[MATN * MATN];
    static double sink;

    static void ResetDst()
    {
        for (int i = 0; i < N; i++) dst[i] = (i + 1) * 0.5;
    }

    static double KernelScalar()
    {
        double x = 1.0;
        for (int i = 0; i < 20000000; i++) x = x * 1.0000001 + 0.0000001;
        return x;
    }

    static double KernelSum()
    {
        double s = 0.0;
        for (int r = 0; r < 40; r++)
            for (int i = 0; i < N; i++) s = s + a[i];
        return s;
    }

    static double KernelDot()
    {
        double s = 0.0;
        for (int r = 0; r < 40; r++)
            for (int i = 0; i < N; i++) s = s + a[i] * 1.5;
        return s;
    }

    static double KernelSumF32()
    {
        double s = 0.0;
        for (int r = 0; r < 40; r++)
            for (int i = 0; i < N; i++) s = s + fa[i];
        return s;
    }

    static double KernelMap()
    {
        for (int r = 0; r < 40; r++)
            for (int i = 0; i < N; i++) dst[i] = dst[i] * 1.5 + 0.25;
        double t = 0.0;
        for (int i = 0; i < N; i++) t += dst[i];
        return t;
    }

    static double KernelBranch()
    {
        long s = 0;
        for (long i = 0; i < 20000000; i++)
        {
            if ((i & 3) == 0) s = s + i; else s = s + 1;
        }
        return (double)s;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    static double Leaf(double x, double y) => x * 1.0000001 + y;

    static double KernelCall()
    {
        double s = 1.0;
        for (int i = 0; i < 20000000; i++) s = Leaf(s, 0.0000001);
        return s;
    }

    static double KernelMatmul()
    {
        for (int i = 0; i < MATN; i++)
            for (int j = 0; j < MATN; j++)
            {
                double s = 0.0;
                for (int k = 0; k < MATN; k++) s = s + ma[i * MATN + k] * mb[k * MATN + j];
                mc[i * MATN + j] = s;
            }
        return mc[0];
    }

    static double Bench(Func<double> f, double elems, int reps, int warmups, bool resetDst)
    {
        for (int w = 0; w < warmups; w++)
        {
            sink = f();
            if (resetDst) ResetDst();
        }
        double best = 1e30;
        for (int r = 0; r < reps; r++)
        {
            long t0 = Stopwatch.GetTimestamp();
            sink = f();
            long t1 = Stopwatch.GetTimestamp();
            double dt = (double)(t1 - t0) * 1e9 / Stopwatch.Frequency;
            if (dt < best) best = dt;
        }
        return best / elems;
    }

    static void Main(string[] args)
    {
        int reps = args.Length > 0 ? int.Parse(args[0]) : 3;
        int warmups = args.Length > 1 ? int.Parse(args[1]) : 40;
        for (int i = 0; i < N; i++)
        {
            double v = (i + 1) * 0.5;
            a[i] = v; dst[i] = v; fa[i] = (float)v;
        }
        for (int i = 0; i < MATN; i++)
            for (int j = 0; j < MATN; j++)
            {
                double v = ((i + j) % 7) * 0.5 + 1.0;
                ma[i * MATN + j] = v; mb[i * MATN + j] = v;
            }
        var rows = new (string, Func<double>, double)[]
        {
            ("scalar_f64", KernelScalar, 20000000.0),
            ("sum_f64", KernelSum, 2621440.0),
            ("dot_f64", KernelDot, 2621440.0),
            ("sum_f32", KernelSumF32, 2621440.0),
            ("map_f64", KernelMap, 2621440.0),
            ("branch_f64", KernelBranch, 20000000.0),
            ("call_f64", KernelCall, 20000000.0),
            ("matmul_f64", KernelMatmul, 16777216.0),
        };
        foreach (var (name, f, elems) in rows)
        {
            double ns = Bench(f, elems, reps, warmups, name == "map_f64");
            Console.WriteLine($"{name} {ns:F9} {sink:F9}");
        }
    }
}
"""

HELLO_CS = """using System;
Console.WriteLine("hello");
"""

HELLO_COSMIC = '#%math = float64\nprint("hello")\n'

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _find_dotnet(arg: str | None) -> str:
    if arg:
        return arg
    for c in (shutil.which("dotnet"), r"C:\Program Files\dotnet\dotnet.exe"):
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_ryujit: dotnet not found (pass --dotnet PATH)")


def _cosmic_sources(extra: str) -> dict[str, str]:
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


def _parse_kernels(text: str, dst: dict, key: str):
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] in dst:
            dst[parts[0]][key] = float(parts[1])


class _PMC(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]


def _peak_ws_mb(cmd, env=None, runs: int = 3) -> float:
    if sys.platform != "win32":
        return 0.0
    psapi = ctypes.WinDLL("psapi")
    kernel32 = ctypes.WinDLL("kernel32")
    psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(_PMC), wintypes.DWORD]
    best = 0
    for _ in range(runs):
        p = subprocess.Popen([str(c) for c in cmd], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, env=env)
        h = kernel32.OpenProcess(0x0400 | 0x0010, False, p.pid)
        peak = 0
        while p.poll() is None:
            c = _PMC()
            c.cb = ctypes.sizeof(c)
            if psapi.GetProcessMemoryInfo(h, ctypes.byref(c), c.cb):
                peak = max(peak, c.PeakWorkingSetSize)
            time.sleep(0.001)
        kernel32.CloseHandle(h)
        best = max(best, peak)
    return best / (1024.0 * 1024.0)


def _timed(cmd, cwd=ROOT, env=None, runs: int = 1):
    best = 1e30
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        r = _run(cmd, cwd=cwd, env=env)
        dt = time.perf_counter() - t0
        if r.returncode != 0:
            return None, r
        if dt < best:
            best = dt
        out = r
    return best, out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--warmups", type=int, default=40,
                    help="warm-up calls per kernel before the timed reps (tier-up)")
    ap.add_argument("--dotnet", default=None, help="path to dotnet.exe")
    ap.add_argument("--aot", action="store_true", help="also build and time Cosmic AOT executables")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    dotnet = _find_dotnet(args.dotnet)
    ver = _run([dotnet, "--version"]).stdout.decode().strip()
    sdk_ver = _run([dotnet, "--version"]).stdout.decode().strip()

    results = {name: {} for name in KERNEL_ORDER}
    misc: dict = {}

    with tempfile.TemporaryDirectory(prefix="bench_vs_ryujit_") as td:
        tmp = Path(td)
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        proj = tmp / "Kernels"
        proj.mkdir()
        (proj / "Kernels.csproj").write_text(CSPROJ, encoding="utf-8")
        (proj / "Program.cs").write_text(PROGRAM_CS, encoding="utf-8")

        # 1. Build (Release).
        t0 = time.perf_counter()
        r = _run([dotnet, "build", "-c", "Release", "--nologo", "-v", "q"], cwd=proj)
        misc["build_seconds"] = time.perf_counter() - t0
        if r.returncode != 0:
            print("dotnet build failed:\n" + (r.stdout + r.stderr).decode("utf-8", "replace"),
                  file=sys.stderr)
            return 1
        exe = proj / "bin" / "Release" / "net11.0" / ("Kernels.exe" if sys.platform == "win32"
                                                       else "Kernels")
        if not exe.is_file():
            print(f"missing {exe}", file=sys.stderr)
            return 1
        misc["exe_bytes"] = exe.stat().st_size
        dll = exe.with_suffix(".dll")
        if dll.is_file():
            misc["dll_bytes"] = dll.stat().st_size

        # 2. Run the two JIT configurations.
        env_opt = dict(os.environ)
        env_opt["DOTNET_TieredCompilation"] = "0"
        env_opt["DOTNET_ReadyToRun"] = "0"
        env_tiered = dict(os.environ)
        env_tiered.pop("DOTNET_TieredCompilation", None)

        for label, env in (("ryujit_tiered", env_tiered), ("ryujit_opt", env_opt)):
            rr = _run([exe, str(args.reps), str(args.warmups)], env=env)
            if rr.returncode != 0:
                print(f"run failed ({label}):\n{rr.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
            _parse_kernels(rr.stdout.decode(), results, label)
        misc["peak_ws_tiered_mb"] = _peak_ws_mb([exe, "1", "5"], env=env_tiered)
        misc["peak_ws_opt_mb"] = _peak_ws_mb([exe, "1", "5"], env=env_opt)

        # 3. Cosmic.
        for label, extra in (("cosmic_jit", ""), ("cosmic_fma", "#%fma = on\n"),
                             ("cosmic_optin", "#%reassoc = on\n#%fma = on\n")):
            sources = _cosmic_sources(extra)
            for name in KERNEL_ORDER:
                src_file = tmp / f"{name}_{label}.cos"
                src_file.write_text(sources[name], encoding="utf-8")
                ns, _ = b22._cosmic_measure(
                    [cosmic, "run", src_file, "--no-cache", "--jit-threshold", "1", "-O2"],
                    args.reps, tmp, cosmic)
                results[name][label] = ns
                if args.aot:
                    aexe = tmp / f"{name}_{label}.exe"
                    r = _run([cosmic, "build", src_file, "--x64", "-O2", "-q", "-o", aexe])
                    if r.returncode != 0:
                        print(f"AOT build failed for {name} ({label}):\n"
                              f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                        return 1
                    ans, _ = b22._cosmic_measure([aexe], args.reps, tmp, cosmic)
                    results[name][label + "_aot"] = ans

        # 4. Misc: hello build/run/startup, cosmic build of the eight kernels.
        hproj = tmp / "Hello"
        hproj.mkdir()
        (hproj / "Hello.csproj").write_text(CSPROJ, encoding="utf-8")
        (hproj / "Program.cs").write_text(HELLO_CS, encoding="utf-8")
        t0 = time.perf_counter()
        r = _run([dotnet, "build", "-c", "Release", "--nologo", "-v", "q"], cwd=hproj)
        misc["hello_build_seconds"] = time.perf_counter() - t0
        hello_exe = hproj / "bin" / "Release" / "net11.0" / ("Hello.exe" if sys.platform == "win32"
                                                             else "Hello")
        if r.returncode == 0 and hello_exe.is_file():
            misc["hello_exe_bytes"] = hello_exe.stat().st_size
            best = 1e30
            for _ in range(5):
                dt, _ = _timed([hello_exe])
                if dt is not None:
                    best = min(best, dt)
            misc["hello_startup_seconds"] = best

        hello_c = tmp / "hello.cos"
        hello_cosmic = tmp / "hello_cosmic.exe"
        hello_c.write_text(HELLO_COSMIC, encoding="utf-8")
        t0 = time.perf_counter()
        r = _run([cosmic, "build", hello_c, "--x64", "-O2", "-q", "-o", hello_cosmic])
        misc["cosmic_hello_build_seconds"] = time.perf_counter() - t0
        if r.returncode == 0 and hello_cosmic.is_file():
            misc["cosmic_hello_bytes"] = hello_cosmic.stat().st_size
            best = 1e30
            for _ in range(5):
                dt, _ = _timed([hello_cosmic])
                if dt is not None:
                    best = min(best, dt)
            misc["cosmic_hello_startup_seconds"] = best
        dt, _ = _timed([cosmic, "run", hello_c, "--no-cache", "-O2"], runs=2)
        misc["cosmic_run_hello_seconds"] = dt
        dt, _ = _timed([dotnet, "run", "-c", "Release", "--no-build", "--project", str(hproj)],
                       runs=2)
        misc["ryujit_run_hello_seconds"] = dt

        t0 = time.perf_counter()
        misc_sources = _cosmic_sources("")
        for name in KERNEL_ORDER:
            src_file = tmp / f"{name}_misc.cos"
            src_file.write_text(misc_sources[name], encoding="utf-8")
            oexe = tmp / f"{name}_misc.exe"
            r = _run([cosmic, "build", src_file, "--x64", "-O2", "-q", "-o", oexe])
            if r.returncode != 0:
                print(f"cosmic build failed for {name}:\n{r.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
        misc["cosmic_build_kernels_seconds"] = time.perf_counter() - t0

        # clrjit (RyuJIT) version, from the installed runtime.
        misc["dotnet_sdk"] = sdk_ver

    if args.json:
        print(json.dumps({"dotnet": ver, "tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results, "misc": misc}, indent=2))
        return 0

    cols = ["ryujit_tiered", "ryujit_opt", "cosmic_jit", "cosmic_fma", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(f"dotnet {ver}  (clrjit/RyuJIT)")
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
    variants = [("jit", "cosmic_jit"), ("fma", "cosmic_fma"), ("opt-in", "cosmic_optin")]
    if args.aot:
        variants.append(("aot", "cosmic_jit_aot"))
        variants.append(("aot+opt", "cosmic_optin_aot"))
    print("ratios (cosmic / ryujit, <1 means Cosmic is faster):")
    hdr = "".join(f"{v + '/' + g:>18}" for v, _ in variants for g in ("ryujit_tiered", "ryujit_opt"))
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in ("ryujit_tiered", "ryujit_opt"):
                cells += f"{row[key] / row[g]:>17.2f}x"
        print(f"{name:<11}{cells}")
    print("misc:")
    for k, v in misc.items():
        if v is None or isinstance(v, str):
            if isinstance(v, str):
                print(f"  {k:<34} {v}")
            continue
        if k.endswith("_seconds"):
            print(f"  {k:<34} {v * 1000:9.1f} ms")
        elif k.endswith("_mb"):
            print(f"  {k:<34} {v:9.1f} MB")
        elif k.endswith("_bytes"):
            print(f"  {k:<34} {v:9d} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
