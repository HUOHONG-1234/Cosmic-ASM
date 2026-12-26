#!/usr/bin/env python3
"""v22.2: benchmark the Cosmic ASM numeric kernels against Rust.

Builds one Cargo crate with the same eight kernels as scripts/bench_v22.py
under `-C opt-level=3` and `-C opt-level=3 -C target-cpu=native`, times them
with std::time::Instant (QPC on Windows), and compares against the Cosmic ASM
JIT (default IEEE vs #%fma/#%reassoc opt-in) and optionally AOT.

Rust has no fast-math / no fp reassociation (rustc keeps `a*k + c` unfused by
default, like -ffp-contract=off), so the kernels are written the way a Rust
programmer would: slice loops with LLVM bounds-check elimination.

Usage:
    python scripts/bench_vs_rust.py [--reps N] [--cargo PATH] [--aot] [--json]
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

RUST_MAIN = r'''
use std::env;
use std::time::Instant;

const N: usize = 65536;

fn leaf(x: f64, y: f64) -> f64 {
    x * 1.0000001 + y
}

fn kernel_scalar() -> f64 {
    let mut x = 1.0f64;
    for _ in 0..20_000_000 {
        x = x * 1.0000001 + 0.0000001;
    }
    x
}

fn kernel_call() -> f64 {
    let mut s = 1.0f64;
    for _ in 0..20_000_000 {
        s = leaf(s, 0.0000001);
    }
    s
}

fn kernel_sum(a: &[f64]) -> f64 {
    let mut s = 0.0f64;
    for _ in 0..40 {
        for i in 0..a.len() {
            s += a[i];
        }
    }
    s
}

fn kernel_dot(a: &[f64]) -> f64 {
    let mut s = 0.0f64;
    for _ in 0..40 {
        for i in 0..a.len() {
            s += a[i] * 1.5;
        }
    }
    s
}

fn kernel_sum_f32(fa: &[f32]) -> f64 {
    let mut s = 0.0f64;
    for _ in 0..40 {
        for i in 0..fa.len() {
            s += fa[i] as f64;
        }
    }
    s
}

fn kernel_map(dst: &mut [f64]) -> f64 {
    for _ in 0..40 {
        for i in 0..dst.len() {
            dst[i] = dst[i] * 1.5 + 0.25;
        }
    }
    let mut t = 0.0f64;
    for i in 0..dst.len() {
        t += dst[i];
    }
    t
}

fn kernel_branch() -> f64 {
    let mut s: i64 = 0;
    for i in 0..20_000_000i64 {
        if (i & 3) == 0 {
            s += i;
        } else {
            s += 1;
        }
    }
    s as f64
}

fn kernel_matmul(ma: &[f64], mb: &[f64], mc: &mut [f64]) -> f64 {
    let n = 256usize;
    for i in 0..n {
        for j in 0..n {
            let mut s = 0.0f64;
            for k in 0..n {
                s += ma[i * n + k] * mb[k * n + j];
            }
            mc[i * n + j] = s;
        }
    }
    mc[0]
}

fn bench<F: FnMut() -> f64>(mut f: F, reps: usize) -> (f64, f64) {
    let _ = f();
    let _ = f();
    let mut best = f64::MAX;
    let mut sink = 0.0f64;
    for _ in 0..reps {
        let t0 = Instant::now();
        sink = f();
        let dt = t0.elapsed().as_secs_f64();
        if dt < best {
            best = dt;
        }
    }
    (best, sink)
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let reps: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(3);

    let mut a: Vec<f64> = (0..N).map(|i| (i + 1) as f64 * 0.5).collect();
    let mut dst: Vec<f64> = a.clone();
    let fa: Vec<f32> = a.iter().map(|&v| v as f32).collect();
    let mut ma = vec![0.0f64; 256 * 256];
    let mut mb = vec![0.0f64; 256 * 256];
    let mut mc = vec![0.0f64; 256 * 256];
    for i in 0..256usize {
        for j in 0..256usize {
            let v = ((i + j) % 7) as f64 * 0.5 + 1.0;
            ma[i * 256 + j] = v;
            mb[i * 256 + j] = v;
        }
    }

    let entries: Vec<(&str, Box<dyn FnMut() -> f64>, f64)> = vec![
        ("scalar_f64", Box::new(|| kernel_scalar()), 20_000_000.0),
        ("sum_f64", Box::new(|| kernel_sum(&a)), (N * 40) as f64),
        ("dot_f64", Box::new(|| kernel_dot(&a)), (N * 40) as f64),
        ("sum_f32", Box::new(|| kernel_sum_f32(&fa)), (N * 40) as f64),
        ("map_f64", Box::new(|| kernel_map(&mut dst)), (N * 40) as f64),
        ("branch_f64", Box::new(|| kernel_branch()), 20_000_000.0),
        ("call_f64", Box::new(|| kernel_call()), 20_000_000.0),
        (
            "matmul_f64",
            Box::new(|| kernel_matmul(&ma, &mb, &mut mc)),
            (256.0 * 256.0 * 256.0),
        ),
    ];
    for (name, mut f, elems) in entries {
        let (sec, sink) = bench(&mut f, reps);
        println!("{} {:.9} {:.9}", name, sec * 1e9 / elems, sink);
    }
    // keep `a` alive for the borrow checker story above
    let _ = a.len();
    a.clear();
}
'''

CARGO_TOML = """[package]
name = "cosmic_bench"
version = "0.1.0"
edition = "2021"

[profile.release]
opt-level = 3
debug = false
"""

KERNEL_ORDER = ["scalar_f64", "sum_f64", "dot_f64", "sum_f32", "map_f64",
                "branch_f64", "call_f64", "matmul_f64"]

BUILDS = [
    ("rust_o3", ["-C", "opt-level=3"]),
    ("rust_native", ["-C", "opt-level=3", "-C", "target-cpu=native"]),
]


def _run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def _find_cargo(arg: str | None) -> str:
    if arg:
        return arg
    cands = [
        shutil.which("cargo"),
        os.path.expanduser(r"~\.cargo\bin\cargo.exe"),
        os.path.expanduser("~/.cargo/bin/cargo"),
        r"C:\Program Files\Rust\bin\cargo.exe",
    ]
    for c in cands:
        if c and Path(c).is_file():
            return c
    raise SystemExit("bench_vs_rust: cargo not found (pass --cargo PATH)")


def _cargo_env(cargo_exe: str, extra_rustflags: list[str]) -> dict[str, str]:
    env = dict(os.environ)
    env["PATH"] = str(Path(cargo_exe).parent) + os.pathsep + env.get("PATH", "")
    env.setdefault("CARGO_HOME", os.path.expanduser("~/.cargo"))
    env.setdefault("CARGO_TARGET_DIR", str(Path(tempfile.gettempdir()) / "cosmic_rust_target"))
    flags = " ".join(extra_rustflags)
    env["RUSTFLAGS"] = (env.get("RUSTFLAGS", "") + " " + flags).strip()
    return env


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--cargo", default=None, help="path to cargo.exe / cargo")
    ap.add_argument("--aot", action="store_true", help="also build and time AOT executables (--x64)")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    cargo_exe = _find_cargo(args.cargo)
    rustc_exe = str(Path(cargo_exe).parent / ("rustc.exe" if sys.platform == "win32" else "rustc"))
    rust_version = _run([rustc_exe, "--version"]).stdout.decode("utf-8", "replace").strip()

    results = {name: {} for name in KERNEL_ORDER}
    with tempfile.TemporaryDirectory(prefix="bench_vs_rust_") as td:
        tmp = Path(td)
        crate = tmp / "crate"
        crate.mkdir()
        (crate / "Cargo.toml").write_text(CARGO_TOML, encoding="utf-8")
        (crate / "src").mkdir()
        (crate / "src" / "main.rs").write_text(RUST_MAIN, encoding="utf-8")
        tsc_mhz, core_per_tsc = roof._tsc_info(cosmic, tmp)
        core_ghz = tsc_mhz * core_per_tsc / 1000.0

        for label, flags in BUILDS:
            env = _cargo_env(cargo_exe, flags)
            r = _run([cargo_exe, "build", "--release", "--quiet"], cwd=crate, env=env)
            if r.returncode != 0:
                print(f"cargo build failed ({label}):\n{r.stderr.decode('utf-8', 'replace')}",
                      file=sys.stderr)
                return 1
            target = Path(env["CARGO_TARGET_DIR"]) / "release"
            exe = target / ("cosmic_bench.exe" if sys.platform == "win32" else "cosmic_bench")
            rr = _run([exe, str(args.reps)])
            if rr.returncode != 0:
                print(f"rust run failed ({label}):\n{rr.stderr.decode('utf-8', 'replace')}",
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
        print(json.dumps({"rust_version": rust_version, "tsc_mhz": tsc_mhz,
                          "core_per_tsc": core_per_tsc, "kernels": results}, indent=2))
        return 0

    cols = ["rust_o3", "rust_native", "cosmic_jit", "cosmic_fma", "cosmic_optin"]
    if args.aot:
        cols += ["cosmic_jit_aot", "cosmic_optin_aot"]
    print(rust_version)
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
        variants.append(("aot+opt", "cosmic_optin_aot"))
    print("ratios (cosmic / rust, <1 means Cosmic is faster):")
    hdr = "".join(f"{v + '/' + g:>18}" for v, _ in variants for g in ("rust_o3", "rust_native"))
    print(f"{'kernel':<11}{hdr}")
    for name in KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in ("rust_o3", "rust_native"):
                cells += f"{row[key] / row[g]:>17.2f}x"
        print(f"{name:<11}{cells}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
