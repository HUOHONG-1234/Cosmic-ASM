#!/usr/bin/env python3
"""v22.2: benchmark the Cosmic ASM numeric kernels against Go.

Builds one Go file with the same eight kernels as scripts/bench_v22.py
(default GOAMD64=v1 and GOAMD64=v3 builds), times them with time.Now (QPC on
Windows), and compares against the Cosmic ASM JIT (default IEEE vs
#%fma/#%reassoc opt-in) and optionally AOT.  Reports ns/op and core cycles/op.

Usage:
    python scripts/bench_vs_go.py [--reps N] [--go PATH] [--aot] [--json]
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
import bench_roofline as roof  # noqa: E402

GO_SOURCE = r"""
package main

import (
	"fmt"
	"os"
	"strconv"
)

const N = 65536

var a [N]float64
var dst [N]float64
var fa [N]float32
var sink float64

var MA [256 * 256]float64
var MB [256 * 256]float64
var MC [256 * 256]float64

func kernelScalar() float64 {
	x := 1.0
	for i := 0; i < 20000000; i++ {
		x = x*1.0000001 + 0.0000001
	}
	return x
}

func kernelSum() float64 {
	s := 0.0
	for r := 0; r < 40; r++ {
		for i := 0; i < N; i++ {
			s = s + a[i]
		}
	}
	return s
}

func kernelDot() float64 {
	s := 0.0
	for r := 0; r < 40; r++ {
		for i := 0; i < N; i++ {
			s = s + a[i]*1.5
		}
	}
	return s
}

func kernelSumF32() float64 {
	s := 0.0
	for r := 0; r < 40; r++ {
		for i := 0; i < N; i++ {
			s = s + float64(fa[i])
		}
	}
	return s
}

func kernelMap() float64 {
	t := 0.0
	for r := 0; r < 40; r++ {
		for i := 0; i < N; i++ {
			dst[i] = dst[i]*1.5 + 0.25
		}
	}
	for i := 0; i < N; i++ {
		t += dst[i]
	}
	return t
}

func kernelBranch() float64 {
	var s int64
	for i := int64(0); i < 20000000; i++ {
		if (i & 3) == 0 {
			s = s + i
		} else {
			s = s + 1
		}
	}
	return float64(s)
}

func leaf(x, y float64) float64 { return x*1.0000001 + y }

func kernelCall() float64 {
	s := 1.0
	for i := 0; i < 20000000; i++ {
		s = leaf(s, 0.0000001)
	}
	return s
}

func kernelMatmul() float64 {
	const n = 256
	for i := 0; i < n; i++ {
		for j := 0; j < n; j++ {
			v := float64((i+j)%7)*0.5 + 1.0
			MA[i*n+j] = v
			MB[i*n+j] = v
		}
	}
	for i := 0; i < n; i++ {
		for j := 0; j < n; j++ {
			s := 0.0
			for k := 0; k < n; k++ {
				s = s + MA[i*n+k]*MB[k*n+j]
			}
			MC[i*n+j] = s
		}
	}
	return MC[0]
}

type entry struct {
	name  string
	fn    func() float64
	elems float64
}

func bench(fn func() float64, reps int) float64 {
	fn()
	fn()
	best := 1e30
	for r := 0; r < reps; r++ {
		t0 := nowSec()
		sink = fn()
		dt := nowSec() - t0
		if dt < best {
			best = dt
		}
	}
	return best
}

func main() {
	reps := 3
	if len(os.Args) > 1 {
		if v, err := strconv.Atoi(os.Args[1]); err == nil {
			reps = v
		}
	}
	for i := 0; i < N; i++ {
		v := float64(i+1) * 0.5
		a[i] = v
		dst[i] = v
		fa[i] = float32(v)
	}
	entries := []entry{
		{"scalar_f64", kernelScalar, 20000000.0},
		{"sum_f64", kernelSum, float64(N) * 40},
		{"dot_f64", kernelDot, float64(N) * 40},
		{"sum_f32", kernelSumF32, float64(N) * 40},
		{"map_f64", kernelMap, float64(N) * 40},
		{"branch_f64", kernelBranch, 20000000.0},
		{"call_f64", kernelCall, 20000000.0},
		{"matmul_f64", kernelMatmul, 256.0 * 256 * 256},
	}
	for _, e := range entries {
		sec := bench(e.fn, reps)
		fmt.Printf("%s %.9f %.9f\n", e.name, sec*1e9/e.elems, sink)
	}
}
"""

# Go's time.Now() on Windows is too coarse for millisecond-scale kernels, so the
# clock goes straight to QueryPerformanceCounter there.
GO_CLOCK_WIN = r"""//go:build windows

package main

import (
	"syscall"
	"unsafe"
)

var (
	k32     = syscall.NewLazyDLL("kernel32.dll")
	procQPC = k32.NewProc("QueryPerformanceCounter")
	procQPF = k32.NewProc("QueryPerformanceFrequency")
	qpfreq  uint64
)

func init() {
	r, _, _ := procQPF.Call(uintptr(unsafe.Pointer(&qpfreq)))
	if r == 0 || qpfreq == 0 {
		qpfreq = 1
	}
}

func nowSec() float64 {
	var c int64
	procQPC.Call(uintptr(unsafe.Pointer(&c)))
	return float64(c) / float64(qpfreq)
}
"""

GO_CLOCK_OTHER = r"""//go:build !windows

package main

import "time"

func nowSec() float64 { return float64(time.Now().UnixNano()) / 1e9 }
"""

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]

BUILDS = [
    ("go_v1", {"GOAMD64": "v1"}),
    ("go_v3", {"GOAMD64": "v3"}),
]


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _find_go(arg: str | None) -> str:
    if arg:
        return arg
    cands = [
        shutil.which("go"),
        r"C:\Program Files\Go\bin\go.exe",
        r"C:\Go\bin\go.exe",
        os.path.expanduser(r"~\go\bin\go.exe"),
        "/usr/local/go/bin/go",
    ]
    for c in cands:
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_go: go not found (pass --go PATH)")


def _go_env(go_exe: str, extra: dict[str, str]) -> dict[str, str]:
    env = dict(os.environ)
    env["PATH"] = str(Path(go_exe).parent) + os.pathsep + env.get("PATH", "")
    env.setdefault("GO111MODULE", "off")
    env.setdefault("GOCACHE", str(Path(tempfile.gettempdir()) / "cosmic_gocache"))
    env.setdefault("GOFLAGS", "-mod=mod")
    env.update(extra)
    return env


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--go", default=None, help="path to go.exe / go")
    ap.add_argument("--aot", action="store_true", help="also build and time AOT executables (--x64)")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    go_exe = _find_go(args.go)
    go_version = _run([go_exe, "version"]).stdout.decode("utf-8", "replace").strip()

    results = {name: {} for name in KERNEL_ORDER}
    with tempfile.TemporaryDirectory(prefix="bench_vs_go_") as td:
        tmp = Path(td)
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        godir = tmp / "go"
        godir.mkdir()
        (godir / "kernels.go").write_text(GO_SOURCE, encoding="utf-8")
        (godir / "clock_windows.go").write_text(GO_CLOCK_WIN, encoding="utf-8")
        (godir / "clock_other.go").write_text(GO_CLOCK_OTHER, encoding="utf-8")
        (godir / "go.mod").write_text("module bench\n\ngo 1.21\n", encoding="utf-8")
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        for label, extra in BUILDS:
            exe = tmp / f"kernels_{label}.exe"
            env = _go_env(go_exe, extra)
            r = _run([go_exe, "build", "-o", exe, "."], cwd=godir, env=env)
            if r.returncode != 0:
                print(f"go build failed ({label}):\n{r.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
            rr = _run([exe, str(args.reps)])
            if rr.returncode != 0:
                print(f"go run failed ({label}):\n{rr.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
            for line in rr.stdout.decode().splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[0] in results:
                    results[parts[0]][label] = float(parts[1])

        for label, extra in (("cosmic_jit", ""), ("cosmic_fma", "#%fma = on\n"),
                             ("cosmic_optin", "#%reassoc = on\n#%fma = on\n")):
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
        print(json.dumps({"go_version": go_version, "tsc_mhz": tsc_mhz,
                          "core_per_tsc": core_per_tsc, "kernels": results}, indent=2))
        return 0

    cols = ["go_v1", "go_v3", "cosmic_jit", "cosmic_fma", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(go_version)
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
    print("ratios (cosmic / go, <1 means Cosmic is faster):")
    hdr = "".join(f"{v + '/' + g:>18}" for v, _ in variants for g in ("go_v1", "go_v3"))
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in ("go_v1", "go_v3"):
                cells += f"{row[key] / row[g]:>17.2f}x"
        print(f"{name:<11}{cells}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
