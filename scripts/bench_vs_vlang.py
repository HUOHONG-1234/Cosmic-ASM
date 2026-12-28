#!/usr/bin/env python3
"""v22.5: benchmark the Cosmic ASM numeric kernels against V (vlang).

V 0.5.3 compiles to C and then invokes a C compiler. On Windows the bundled
default is TinyCC; `-cc gcc` uses MinGW gcc *without any -O flag* (-O0) unless
an explicit level is given. The columns are:

  v_tcc        `v -o` (default: bundled TinyCC, no optimisation)
  v_gcc        `v -cc gcc` (gcc, no -O -> -O0; the default gcc path)
  v_gcc_o3     `v -cc gcc -O3`
  v_gcc_o3_nobc `v -cc gcc -O3 -no-bounds-checking` (drops v_fixed_index)
  v_best       the same plus `-cflags "-march=native"` (lets gcc contract FMA)

`-prod` (V's production mode) is not usable here: it passes -flto and MinGW's
ld cannot run lto-wrapper in this environment, so the explicit -O3 path is
used instead.

The eight kernels are the same as scripts/bench_v22.py and match the Go /
Goose harnesses (same initial arrays, trip counts and normalisation). Timing
is inside the program with time.sys_mono_now() (ns), best of --reps after two
warm-up calls. Cosmic is measured the same way as in scripts/bench_vs_go.py.

Runs compiled for win-x64.

Usage:
    python scripts/bench_vs_vlang.py [--reps N] [--v PATH] [--aot] [--self]
                                      [--quick] [--json]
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

V_SOURCE = r"""import time
import os

const n = 65536
const matn = 256

__global a = [n]f64{}
__global dst = [n]f64{}
__global fa = [n]f32{}
__global ma = [matn * matn]f64{}
__global mb = [matn * matn]f64{}
__global mc = [matn * matn]f64{}
__global g_sink = f64(0)

fn kernel_scalar() f64 {
	mut x := 1.0
	for _ in 0 .. 20000000 {
		x = x * 1.0000001 + 0.0000001
	}
	return x
}

fn kernel_sum() f64 {
	mut s := 0.0
	for _ in 0 .. 40 {
		for i in 0 .. n {
			s = s + a[i]
		}
	}
	return s
}

fn kernel_dot() f64 {
	mut s := 0.0
	for _ in 0 .. 40 {
		for i in 0 .. n {
			s = s + a[i] * 1.5
		}
	}
	return s
}

fn kernel_sum_f32() f64 {
	mut s := 0.0
	for _ in 0 .. 40 {
		for i in 0 .. n {
			s = s + fa[i]
		}
	}
	return s
}

fn kernel_map() f64 {
	for _ in 0 .. 40 {
		for i in 0 .. n {
			dst[i] = dst[i] * 1.5 + 0.25
		}
	}
	mut t := 0.0
	for i in 0 .. n {
		t += dst[i]
	}
	return t
}

fn kernel_branch() f64 {
	mut s := i64(0)
	for i in i64(0) .. 20000000 {
		if (i & 3) == 0 {
			s = s + i
		} else {
			s = s + 1
		}
	}
	return f64(s)
}

@[inline]
fn leaf(x f64, y f64) f64 {
	return x * 1.0000001 + y
}

fn kernel_call() f64 {
	mut s := 1.0
	for _ in 0 .. 20000000 {
		s = leaf(s, 0.0000001)
	}
	return s
}

fn kernel_matmul() f64 {
	for i in 0 .. matn {
		for j in 0 .. matn {
			mut s := 0.0
			for k in 0 .. matn {
				s = s + ma[i * matn + k] * mb[k * matn + j]
			}
			mc[i * matn + j] = s
		}
	}
	return mc[0]
}

fn bench(f fn () f64, elems f64, reps int) f64 {
	g_sink = f()
	g_sink = f()
	mut best := 1e30
	for _ in 0 .. reps {
		t0 := time.sys_mono_now()
		g_sink = f()
		dt := f64(time.sys_mono_now() - t0)
		if dt < best {
			best = dt
		}
	}
	return best / elems
}

fn report(name string, ns f64) {
	println('${name} ${ns:.9f} ${g_sink:.9f}')
}

fn main() {
	for i in 0 .. n {
		v := f64(i + 1) * 0.5
		a[i] = v
		dst[i] = v
		fa[i] = f32(v)
	}
	for i in 0 .. matn {
		for j in 0 .. matn {
			v := f64((i + j) % 7) * 0.5 + 1.0
			ma[i * matn + j] = v
			mb[i * matn + j] = v
		}
	}
	mut reps := 3
	if os.args.len > 1 {
		reps = os.args[1].int()
	}
	report('scalar_f64', bench(kernel_scalar, 20000000.0, reps))
	report('sum_f64', bench(kernel_sum, 2621440.0, reps))
	report('dot_f64', bench(kernel_dot, 2621440.0, reps))
	report('sum_f32', bench(kernel_sum_f32, 2621440.0, reps))
	report('map_f64', bench(kernel_map, 2621440.0, reps))
	report('branch_f64', bench(kernel_branch, 20000000.0, reps))
	report('call_f64', bench(kernel_call, 20000000.0, reps))
	report('matmul_f64', bench(kernel_matmul, 16777216.0, reps))
}
"""

HELLO_V = "fn main() {\n\tprintln('hello')\n}\n"
HELLO_COSMIC = '#%math = float64\nprint("hello")\n'

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]

# (label, extra v flags)
V_BUILDS = [
    ("v_tcc", []),
    ("v_gcc", ["-cc", "gcc"]),
    ("v_gcc_o3", ["-cc", "gcc", "-O3"]),
    ("v_gcc_o3_nobc", ["-cc", "gcc", "-O3", "-no-bounds-checking"]),
    ("v_best", ["-cc", "gcc", "-O3", "-no-bounds-checking", "-cflags", "-march=native"]),
]

V_QUICK_BUILDS = [("v_tcc", []), ("v_gcc_o3_nobc", ["-cc", "gcc", "-O3", "-no-bounds-checking"])]


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _find_v(arg: str | None) -> str:
    if arg:
        return arg
    cands = [
        os.environ.get("VLANG"),
        shutil.which("v"),
        r"D:\ASM\vlang\v\v.exe",
        os.path.expanduser(r"~\vlang\v\v.exe"),
    ]
    for c in cands:
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_vlang: v.exe not found (pass --v PATH or set VLANG)")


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


def _peak_ws_mb(cmd, runs: int = 3) -> float:
    """Peak working set of a child process, sampled with GetProcessMemoryInfo."""
    if sys.platform != "win32":
        return 0.0
    psapi = ctypes.WinDLL("psapi")
    kernel32 = ctypes.WinDLL("kernel32")
    psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(_PMC), wintypes.DWORD]
    best = 0
    for _ in range(runs):
        p = subprocess.Popen([str(c) for c in cmd], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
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
    ap.add_argument("--v", default=None, help="path to v.exe")
    ap.add_argument("--aot", action="store_true", help="also build and time Cosmic AOT executables")
    ap.add_argument("--quick", action="store_true",
                    help="only v_tcc and v_gcc_o3_nobc (skip the slow gcc -O3 variants)")
    ap.add_argument("--self", action="store_true",
                    help="also time V self-compilation (slow) and Cosmic's bootstrap")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    cosmicc = ROOT / "native" / "build" / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    v_exe = _find_v(args.v)
    vversion = _run([v_exe, "version"]).stdout.decode("utf-8", "replace").strip()

    env = dict(os.environ)
    # V sends failing C compiler diagnostics to bugs.vlang.io by default; keep
    # the benchmark offline.
    env["V_C_ERROR_BUG_REPORT_DISABLED"] = "1"

    results = {name: {} for name in KERNEL_ORDER}
    misc: dict = {}
    builds = V_QUICK_BUILDS if args.quick else V_BUILDS

    with tempfile.TemporaryDirectory(prefix="bench_vs_vlang_") as td:
        tmp = Path(td)
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        src = tmp / "kernels.v"
        src.write_text(V_SOURCE, encoding="utf-8")

        # 1. V builds.
        for label, flags in builds:
            exe = tmp / f"{label}.exe"
            t0 = time.perf_counter()
            r = _run([v_exe, "-enable-globals"] + flags + ["-o", exe, src], cwd=tmp, env=env)
            dt = time.perf_counter() - t0
            if r.returncode != 0:
                print(f"v build failed ({label}):\n{r.stderr.decode('utf-8', 'replace')[-2000:]}",
                      file=sys.stderr)
                return 1
            misc[f"compile_{label}_seconds"] = dt
            misc[f"size_{label}_bytes"] = exe.stat().st_size
            rr = _run([exe, str(args.reps)])
            if rr.returncode != 0:
                print(f"v exe failed ({label}):\n{rr.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
            _parse_kernels(rr.stdout.decode(), results, label)
            if label in ("v_tcc", "v_best", "v_gcc_o3_nobc"):
                misc[f"peak_ws_{label}_mb"] = _peak_ws_mb([exe, "1"])

        # 2. V front end only (no C compiler): how long the "fast compiler" takes.
        fe = tmp / "kernels.c"
        t0 = time.perf_counter()
        r = _run([v_exe, "-enable-globals", "-o", fe, src], cwd=tmp, env=env)
        misc["compile_v_frontend_only_seconds"] = time.perf_counter() - t0
        if fe.is_file():
            misc["v_generated_c_bytes"] = fe.stat().st_size

        # 3. Cosmic: JIT + optional AOT.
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
                    exe = tmp / f"{name}_{label}.exe"
                    r = _run([cosmic, "build", src_file, "--x64", "-O2", "-q", "-o", exe])
                    if r.returncode != 0:
                        print(f"AOT build failed for {name} ({label}):\n"
                              f"{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                        return 1
                    ans, _ = b22._cosmic_measure([exe], args.reps, tmp, cosmic)
                    results[name][label + "_aot"] = ans

        # 4. Misc: hello compile/run/startup/size, cosmic compile of the 8 kernels.
        hello_v = tmp / "hello.v"
        hello_c = tmp / "hello.cos"
        hello_v.write_text(HELLO_V, encoding="utf-8")
        hello_c.write_text(HELLO_COSMIC, encoding="utf-8")
        hv = tmp / "hello_v.exe"
        hv_gcc = tmp / "hello_v_gcc.exe"
        hc = tmp / "hello_cosmic.exe"
        for key, cmd, out in (
            ("hello_v_tcc", [v_exe, "-o", hv, hello_v], hv),
            ("hello_v_gcc", [v_exe, "-cc", "gcc", "-o", hv_gcc, hello_v], hv_gcc),
            ("hello_cosmic", [cosmic, "build", hello_c, "--x64", "-O2", "-q", "-o", hc], hc),
        ):
            t0 = time.perf_counter()
            r = _run(cmd, cwd=tmp, env=env)
            misc[f"compile_{key}_seconds"] = time.perf_counter() - t0
            if r.returncode != 0:
                misc[f"compile_{key}_seconds"] = None
            elif out.is_file():
                misc[f"size_{key}_bytes"] = out.stat().st_size
        if hc.is_file():
            misc["hello_cosmic_bytes"] = hc.stat().st_size
        for key, cmd in (("v_run", [v_exe, "run", hello_v]),
                         ("cosmic_run", [cosmic, "run", hello_c, "--no-cache", "-O2"])):
            dt, _ = _timed(cmd, cwd=tmp, env=env, runs=2)
            misc[f"hello_{key}_seconds"] = dt
        if hv.is_file() and hc.is_file():
            for key, exe in (("v", hv), ("cosmic", hc)):
                best = 1e30
                for _ in range(5):
                    dt, _ = _timed([exe])
                    if dt is not None:
                        best = min(best, dt)
                misc[f"startup_{key}_seconds"] = best

        # Cosmic build time for the eight kernels (sum of eight `cosmic build`).
        t0 = time.perf_counter()
        misc_sources = _cosmic_sources("")
        for name in KERNEL_ORDER:
            src_file = tmp / f"{name}_misc.cos"
            src_file.write_text(misc_sources[name], encoding="utf-8")
            exe = tmp / f"{name}_misc.exe"
            r = _run([cosmic, "build", src_file, "--x64", "-O2", "-q", "-o", exe])
            if r.returncode != 0:
                print(f"cosmic build failed for {name}:\n{r.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
        misc["compile_cosmic_kernels_seconds"] = time.perf_counter() - t0
        misc["compile_cosmic_hello_seconds"] = misc.get("compile_hello_cosmic_seconds")

        # 5. Optional: self-compilation.
        if args.self:
            vdir = Path(v_exe).resolve().parent
            for label, flags in (("v_self_gcc", ["-cc", "gcc"]), ("v_self_tcc", ["-cc", "tcc"])):
                out_exe = tmp / f"{label}.exe"
                t0 = time.perf_counter()
                r = _run([v_exe] + flags + ["-o", out_exe, "cmd/v"], cwd=vdir, env=env)
                misc[f"{label}_seconds"] = (time.perf_counter() - t0) if r.returncode == 0 else None
            stage1 = tmp / "stage1.cbc"
            for _ in range(2):
                t0 = time.perf_counter()
                r = _run([cosmicc, ROOT / "native" / "front" / "asm" / "cosmicc.cos", "-o", stage1])
                misc["cosmic_self_bootstrap_seconds"] = (
                    (time.perf_counter() - t0) if r.returncode == 0 else None)
            if stage1.is_file():
                misc["cosmic_stage1_bytes"] = stage1.stat().st_size

    if args.json:
        print(json.dumps({"v": vversion, "tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results, "misc": misc}, indent=2))
        return 0

    cols = [label for label, _ in builds] + ["cosmic_jit", "cosmic_fma", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(vversion)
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
    print("ratios (cosmic / v, <1 means Cosmic is faster):")
    hdr = "".join(f"{v + '/' + g:>20}" for v, _ in variants for g in cols[:len(builds)])
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in cols[:len(builds)]:
                cells += f"{row[key] / row[g]:>19.2f}x"
        print(f"{name:<11}{cells}")

    print("misc:")
    for k, v in misc.items():
        if v is None:
            continue
        if k.endswith("_seconds"):
            print(f"  {k:<42} {v * 1000:9.1f} ms")
        elif k.endswith("_mb"):
            print(f"  {k:<42} {v:9.1f} MB")
        elif k.endswith("_bytes"):
            print(f"  {k:<42} {v:9d} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
