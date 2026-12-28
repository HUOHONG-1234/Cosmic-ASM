#!/usr/bin/env python3
"""v22.5: benchmark the Cosmic ASM numeric kernels against Goose.

Goose (v2026.6) is a memory-safe systems language that compiles to C:

  * goose run   - compiles with the bundled TinyCC and runs in-process,
  * goose build - writes the C and compiles it with gcc (default -O2; the C
                  it emits sets fp-contract(off), so there is no FMA
                  contraction even with -march=native),
  * --native    - the same generated C compiled with gcc -O3 -march=native,
                  i.e. what the generated code could reach with more flags.

The eight kernels are the same as scripts/bench_v22.py (scalar_f64, sum_f64,
dot_f64, sum_f32, map_f64, branch_f64, call_f64, matmul_f64), timed inside
the program with os.clock() (QPC), best of --reps after two warm-up calls.
Cosmic is timed the same way as in scripts/bench_vs_go.py (cpu_cycles()/TSC).

Runs compiled for win-x64.

Usage:
    python scripts/bench_vs_goose.py [--reps N] [--goose PATH] [--aot] [--native] [--json]
"""

from __future__ import annotations

import argparse
import json
import os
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

GOOSE_SOURCE = r"""import std;
import os;

let N = 65536;
let MATN = 256;

var a: f64[N] = [0.0; N];
var dst: f64[N] = [0.0; N];
var fa: f32[N] = [0.0; N];
var MA: f64[MATN * MATN] = [0.0; MATN * MATN];
var MB: f64[MATN * MATN] = [0.0; MATN * MATN];
var MC: f64[MATN * MATN] = [0.0; MATN * MATN];
var g_sink = 0.0;

fn kernel_scalar() -> f64 {
    var x = 1.0;
    var i = 0;
    while i < 20000000 {
        x = x * 1.0000001 + 0.0000001;
        i++;
    }
    return x;
}

fn kernel_sum() -> f64 {
    var s = 0.0;
    var r = 0;
    while r < 40 {
        var i = 0;
        while i < N {
            s = s + a[i];
            i++;
        }
        r++;
    }
    return s;
}

fn kernel_dot() -> f64 {
    var s = 0.0;
    var r = 0;
    while r < 40 {
        var i = 0;
        while i < N {
            s = s + a[i] * 1.5;
            i++;
        }
        r++;
    }
    return s;
}

fn kernel_sum_f32() -> f64 {
    var s = 0.0;
    var r = 0;
    while r < 40 {
        var i = 0;
        while i < N {
            s = s + fa[i];
            i++;
        }
        r++;
    }
    return s;
}

fn kernel_map() -> f64 {
    var r = 0;
    while r < 40 {
        var i = 0;
        while i < N {
            dst[i] = dst[i] * 1.5 + 0.25;
            i++;
        }
        r++;
    }
    var t = 0.0;
    var i = 0;
    while i < N {
        t += dst[i];
        i++;
    }
    return t;
}

fn kernel_branch() -> f64 {
    var s: i64 = 0;
    var i: i64 = 0;
    while i < 20000000 {
        if (i & 3) == 0 {
            s = s + i;
        } else {
            s = s + 1;
        }
        i++;
    }
    return s;
}

fn leaf(x: f64, y: f64) -> f64 {
    return x * 1.0000001 + y;
}

fn kernel_call() -> f64 {
    var s = 1.0;
    var i = 0;
    while i < 20000000 {
        s = leaf(s, 0.0000001);
        i++;
    }
    return s;
}

fn kernel_matmul() -> f64 {
    var i = 0;
    while i < MATN {
        var j = 0;
        while j < MATN {
            var s = 0.0;
            var k = 0;
            while k < MATN {
                s = s + MA[i * MATN + k] * MB[k * MATN + j];
                k++;
            }
            MC[i * MATN + j] = s;
            j++;
        }
        i++;
    }
    return MC[0];
}

fn bench<F: fn() -> f64>(elems: f64, reps: i64) -> f64 {
    g_sink = F();
    g_sink = F();
    var best = 1e30;
    var r = 0;
    while r < reps {
        let t0 = clock();
        g_sink = F();
        let dt = clock() - t0;
        if dt < best {
            best = dt;
        }
        r++;
    }
    return best * 1e9 / elems;
}

fn report(name: const u8[:], ns: f64) {
    var out: u8[>..] = [];
    format(out, name, " ");
    format_flt(out, ns, 9);
    format(out, " ");
    format_flt(out, g_sink, 9);
    format(out, "\n");
    write_stdout(out);
}

fn main() {
    var i = 0;
    while i < N {
        let v = (i + 1) as f64 * 0.5;
        a[i] = v;
        dst[i] = v;
        fa[i] = v as f32;
        i++;
    }
    var mi = 0;
    while mi < MATN {
        var mj = 0;
        while mj < MATN {
            let v = ((mi + mj) % 7) as f64 * 0.5 + 1.0;
            MA[mi * MATN + mj] = v;
            MB[mi * MATN + mj] = v;
            mj++;
        }
        mi++;
    }
    var reps: i64 = 3;
    if arg_count() > 1 {
        var tb: u8[>..] = [];
        arg(1, tb);
        var k = 0;
        var acc: i64 = 0;
        while k < tb.len {
            acc = acc * 10 + (tb[k] - 48);
            k++;
        }
        if acc > 0 {
            reps = acc;
        }
    }
    report("scalar_f64", bench(20000000.0, reps, kernel_scalar));
    report("sum_f64", bench(2621440.0, reps, kernel_sum));
    report("dot_f64", bench(2621440.0, reps, kernel_dot));
    report("sum_f32", bench(2621440.0, reps, kernel_sum_f32));
    report("map_f64", bench(2621440.0, reps, kernel_map));
    report("branch_f64", bench(20000000.0, reps, kernel_branch));
    report("call_f64", bench(20000000.0, reps, kernel_call));
    report("matmul_f64", bench(16777216.0, reps, kernel_matmul));
}
"""

HELLO_GOOSE = """import std;
fn main() { print("hello"); }
"""

HELLO_COSMIC = """#%math = float64
print("hello")
"""

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]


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


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _find_goose(arg: str | None) -> str:
    if arg:
        return arg
    cands = [
        os.environ.get("GOOSE"),
        shutil.which("goose"),
        r"D:\ASM\goose-v2026.6-windows-x64\goose.exe",
        os.path.expanduser(r"~\goose\goose.exe"),
    ]
    for c in cands:
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_goose: goose.exe not found (pass --goose PATH or set GOOSE)")


def _find_gcc() -> str | None:
    cands = [
        shutil.which("gcc"),
        r"C:\Users\Admin\AppData\Local\GnuCOBOL\mingw64\bin\gcc.exe",
    ]
    for c in cands:
        if c and Path(c).is_file():
            return c
    return None


def _parse_kernels(text: str, dst: dict, key: str):
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] in dst:
            dst[parts[0]][key] = float(parts[1])


def _timed(cmd, cwd=ROOT, runs=1):
    best = 1e30
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        r = _run(cmd, cwd=cwd)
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
    ap.add_argument("--goose", default=None, help="path to goose.exe")
    ap.add_argument("--cc", default="gcc", help="C compiler goose build uses (default gcc)")
    ap.add_argument("--aot", action="store_true", help="also build and time Cosmic AOT executables (--x64)")
    ap.add_argument("--native", action="store_true",
                    help="also time the Goose-generated C with gcc -O3 -march=native")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    goose = _find_goose(args.goose)
    gversion = _run([goose, "version"]).stdout.decode("utf-8", "replace").strip()

    results = {name: {} for name in KERNEL_ORDER}
    misc: dict = {}
    with tempfile.TemporaryDirectory(prefix="bench_vs_goose_") as td:
        tmp = Path(td)
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        src = tmp / "kernels.goose"
        src.write_text(GOOSE_SOURCE, encoding="utf-8")

        # 1. goose run: the bundled TinyCC backend, compile + run in-process.
        r = _run([goose, "run", src, "--", str(args.reps)])
        if r.returncode != 0:
            print(f"goose run failed:\n{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
            return 1
        _parse_kernels(r.stdout.decode(), results, "goose_tcc")

        # 2. goose build: generated C compiled by the C compiler (-O2 default).
        t0 = time.perf_counter()
        exe = tmp / "kernels_goose.exe"
        r = _run([goose, "build", src, "-o", exe, "--cc", args.cc])
        misc["goose_build_seconds"] = time.perf_counter() - t0
        if r.returncode != 0:
            print(f"goose build failed:\n{r.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
            return 1
        rr = _run([exe, str(args.reps)])
        if rr.returncode != 0:
            print(f"goose exe failed:\n{rr.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
            return 1
        _parse_kernels(rr.stdout.decode(), results, "goose_gcc")

        # 3. optional: the generated C with gcc -O3 -march=native.
        if args.native:
            gcc = _find_gcc()
            if not gcc:
                print("bench_vs_goose: gcc not found for --native", file=sys.stderr)
                return 2
            gen = tmp / "kernels_gen.c"
            rt = tmp / "rt.c"
            r1 = _run([goose, "-o", gen, src])
            r2 = _run([goose, "--emit-runtime", rt])
            if r1.returncode != 0 or r2.returncode != 0:
                print("goose C emission failed", file=sys.stderr)
                return 1
            rt_o = tmp / "rt_native.o"
            nat = tmp / "kernels_native.exe"
            r3 = _run([gcc, "-O3", "-march=native", "-c", rt, "-o", rt_o])
            r4 = _run([gcc, "-O3", "-march=native", gen, rt_o, "-o", nat])
            if r3.returncode != 0 or r4.returncode != 0:
                print("native build failed:\n" +
                      (r3.stderr + r4.stderr).decode("utf-8", "replace"), file=sys.stderr)
                return 1
            rr = _run([nat, str(args.reps)])
            if rr.returncode != 0:
                print(f"native exe failed:\n{rr.stderr.decode('utf-8', 'replace')}", file=sys.stderr)
                return 1
            _parse_kernels(rr.stdout.decode(), results, "goose_native")

        # 4. Cosmic: JIT (default IEEE / #%fma / #%reassoc + #%fma) and AOT.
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

        # 5. Misc: compile time and process startup on a hello world, plus the
        # Cosmic build time for the same eight kernels (sum of eight builds).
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
        misc["cosmic_build_kernels_seconds"] = time.perf_counter() - t0
        hello_g = tmp / "hello.goose"
        hello_c = tmp / "hello.cos"
        hello_g.write_text(HELLO_GOOSE, encoding="utf-8")
        hello_c.write_text(HELLO_COSMIC, encoding="utf-8")
        gx = tmp / "hello_goose.exe"
        cx = tmp / "hello_cosmic.exe"
        t0 = time.perf_counter()
        r = _run([goose, "build", hello_g, "-o", gx, "--cc", args.cc])
        misc["goose_build_hello_seconds"] = time.perf_counter() - t0
        t0 = time.perf_counter()
        r2 = _run([cosmic, "build", hello_c, "--x64", "-O2", "-q", "-o", cx])
        misc["cosmic_build_hello_seconds"] = time.perf_counter() - t0
        if r.returncode == 0 and r2.returncode == 0:
            misc["goose_exe_bytes"] = gx.stat().st_size
            misc["cosmic_exe_bytes"] = cx.stat().st_size
            best_g, best_c = 1e30, 1e30
            for _ in range(5):
                dt, _ = _timed([gx])
                if dt is not None:
                    best_g = min(best_g, dt)
                dt, _ = _timed([cx])
                if dt is not None:
                    best_c = min(best_c, dt)
            misc["goose_startup_seconds"] = best_g
            misc["cosmic_startup_seconds"] = best_c
        # compile+run for the hello world
        best_g, best_c = 1e30, 1e30
        for _ in range(2):
            dt, _ = _timed([goose, "run", hello_g])
            if dt is not None:
                best_g = min(best_g, dt)
            dt, _ = _timed([cosmic, "run", hello_c, "--no-cache", "-O2"])
            if dt is not None:
                best_c = min(best_c, dt)
        misc["goose_run_hello_seconds"] = best_g
        misc["cosmic_run_hello_seconds"] = best_c

    if args.json:
        print(json.dumps({"goose": gversion, "tsc_mhz": tsc_mhz, "core_per_tsc": core_per_tsc,
                          "kernels": results, "misc": misc}, indent=2))
        return 0

    cols = ["goose_tcc", "goose_gcc"]
    if args.native:
        cols.append("goose_native")
    cols += ["cosmic_jit", "cosmic_fma", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(gversion)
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
    gcols = ["goose_gcc"] + (["goose_native", "goose_tcc"] if args.native else ["goose_tcc"])
    print("ratios (cosmic / goose, <1 means Cosmic is faster):")
    hdr = "".join(f"{v + '/' + g:>20}" for v, _ in variants for g in gcols)
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in gcols:
                if row.get(g) is None:
                    cells += f"{'-':>20}"
                else:
                    cells += f"{row[key] / row[g]:>19.2f}x"
        print(f"{name:<11}{cells}")
    print("misc:")
    for k, v in misc.items():
        if v is None:
            continue
        if k.endswith("_seconds"):
            print(f"  {k:<28} {v * 1000:8.1f} ms")
        elif k.endswith("_bytes"):
            print(f"  {k:<28} {v:8d} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
