#!/usr/bin/env python3
"""v22.1: benchmark the Cosmic ASM numeric kernels against MSVC C builds.

Compiles the same C kernels as scripts/bench_vs_gcc.py with cl.exe under
`/O2`, `/O2 /arch:AVX2` and `/O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox`, times
them with QueryPerformanceCounter, and compares against the Cosmic ASM JIT
(default IEEE vs #%fma/#%reassoc opt-in; v22.4: reassoc is real execution only, folding needs #%fold) and optionally AOT.

cl.exe is invoked through vcvars64.bat (path found with vswhere, GBK-decoded
for the localized install directory).

Usage:
    python scripts/bench_vs_msvc.py [--reps N] [--aot] [--json]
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
import bench_vs_gcc as gccbench  # noqa: E402

BUILDS = [
    ("msvc_o2", "/nologo /O2"),
    ("msvc_avx2", "/nologo /O2 /arch:AVX2"),
    ("msvc_aggr", "/nologo /O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox"),
    ("msvc_aggr_fair", "/nologo /O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox"),
]


def _fair_source() -> str:
    """C_SOURCE with the loop constants behind volatile globals.

    With /fp:fast /GL the compiler otherwise turns scalar/call into closed form
    and hoists the repeated dot/map passes out of the reps loop, which is not
    comparable to any real loop execution. Volatile constants keep the loop
    bodies opaque while leaving the code generation otherwise identical.
    """
    src = gccbench.C_SOURCE
    src = src.replace("static volatile double sink;",
                      "static volatile double sink;\n"
                      "static volatile double VK = 1.0000001, VC = 0.0000001, VK2 = 1.5, VC2 = 0.25;")
    src = src.replace("1.0000001", "VK").replace("0.0000001", "VC")
    src = src.replace("1.5", "VK2").replace("0.25", "VC2")
    # undo the substitutions in the volatile declarations themselves
    src = src.replace("static volatile double VK = VK, VC = VC, VK2 = VK2, VC2 = VC2;",
                      "static volatile double VK = 1.0000001, VC = 0.0000001, VK2 = 1.5, VC2 = 0.25;")
    return src

_CALIB_C = r"""
#include <stdio.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
static double now(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
static double now(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
#endif
int main(void) {
    volatile uint64_t sink; double best = 0;
    uint64_t n = 1000000000ULL;
    for (int r = 0; r < 5; r++) {
        double t0 = now();
        __asm__ __volatile__(
            "mov $1,%%rax\n\tmov %1,%%rcx\n\t1: add $1,%%rax\n\tdec %%rcx\n\t"
            "jnz 1b\n\tmov %%rax,%0\n\t"
            : "=r"(sink) : "r"(n) : "rax", "rcx", "cc");
        double dt = now() - t0;
        if (dt > 0) { double g = (double)n / (dt * 1e9); if (g > best) best = g; }
    }
    printf("%.4f\n", best);
    return 0;
}
"""


def _run(cmd, cwd=ROOT):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd)


def _vcvars() -> str:
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        r = subprocess.run([str(vswhere), "-latest", "-property", "installationPath"],
                           capture_output=True)
        if r.returncode == 0:
            try:
                base = r.stdout.strip().decode("gbk")
            except UnicodeDecodeError:
                base = r.stdout.strip().decode("mbcs", "replace")
            bat = Path(base) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
            if bat.is_file():
                return str(bat)
    raise SystemExit("bench_vs_msvc: vcvars64.bat not found (set VCVARS64 to override)")


def _cl_build(vcvars: str, flags: str, src: Path, exe: Path, tmp: Path) -> None:
    # Pass one command-line string: cmd.exe does not understand the backslash
    # escaping that subprocess.list2cmdline would add around quoted paths.
    cmdline = (f'call "{vcvars}" >nul && cd /d "{tmp}" && '
               f'cl {flags} "{src}" /Fe:"{exe}"')
    comspec = os.environ.get("ComSpec", "cmd.exe")
    r = subprocess.run(f'"{comspec}" /c {cmdline}', shell=False, capture_output=True)
    if r.returncode != 0 or not exe.is_file():
        sys.exit("bench_vs_msvc: cl failed:\n" + r.stdout.decode("utf-8", "replace") +
                 r.stderr.decode("utf-8", "replace"))


def _core_ghz(tmp: Path) -> float:
    c = tmp / "calib.c"
    exe = tmp / "calib.exe"
    c.write_text(_CALIB_C, encoding="utf-8")
    r = _run(["gcc", "-O2", c, "-o", exe])
    if r.returncode != 0:
        return 3.0
    rr = _run([exe])
    try:
        return float(rr.stdout.decode().strip().splitlines()[-1])
    except (ValueError, IndexError):
        return 3.0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--aot", action="store_true", help="also build and time Cosmic AOT executables")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    cosmic = ROOT / "native" / "build" / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not cosmic.is_file():
        print(f"missing {cosmic}", file=sys.stderr)
        return 2
    if sys.platform != "win32":
        print("bench_vs_msvc: Windows only", file=sys.stderr)
        return 2
    vcvars = _vcvars()

    results = {name: {} for name in gccbench.KERNEL_ORDER}
    with tempfile.TemporaryDirectory(prefix="bench_vs_msvc_") as td:
        tmp = Path(td)
        c_src = tmp / "kernels.c"
        c_src.write_text(gccbench.C_SOURCE, encoding="utf-8")
        fair_src = tmp / "kernels_fair.c"
        fair_src.write_text(_fair_source(), encoding="utf-8")
        core_ghz = _core_ghz(tmp)

        for label, flags in BUILDS:
            exe = tmp / f"kernels_{label}.exe"
            _cl_build(vcvars, flags, fair_src if label.endswith("_fair") else c_src, exe, tmp)
            rr = _run([exe, str(args.reps)])
            if rr.returncode != 0:
                print(f"msvc run failed ({label})", file=sys.stderr)
                return 1
            for line in rr.stdout.decode().splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[0] in results:
                    results[parts[0]][label] = float(parts[1])

        for label, extra in (("cosmic_jit", ""), ("cosmic_optin", "#%reassoc = on\n#%fma = on\n")):
            sources = gccbench.cosmic_sources(extra)
            for name in gccbench.KERNEL_ORDER:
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
        print(json.dumps({"core_ghz": core_ghz, "kernels": results}, indent=2))
        return 0

    cols = ["msvc_o2", "msvc_avx2", "msvc_aggr", "msvc_aggr_fair", "cosmic_jit", "cosmic_optin"]
    if args.aot:
        cols.append("cosmic_optin_aot")
    print(f"core={core_ghz:.2f} GHz (dependent add chain)")
    print("ns/op:")
    print(f"{'kernel':<11}" + "".join(f"{c:>18}" for c in cols))
    for name in gccbench.KERNEL_ORDER:
        row = results[name]
        print(f"{name:<11}" + "".join(f"{row.get(c, float('nan')):>18.3f}" for c in cols))
    print("core cycles/op:")
    print(f"{'kernel':<11}" + "".join(f"{c:>18}" for c in cols))
    for name in gccbench.KERNEL_ORDER:
        row = results[name]
        print(f"{name:<11}" + "".join(f"{row.get(c, float('nan')) * core_ghz:>18.2f}" for c in cols))
    variants = [("optin", "cosmic_optin")]
    if args.aot:
        variants.append(("aot", "cosmic_optin_aot"))
    gcc_cols = ["msvc_o2", "msvc_avx2", "msvc_aggr", "msvc_aggr_fair"]
    print("ratios (cosmic / msvc, <1 means Cosmic is faster):")
    print(f"{'kernel':<11}" + "".join(
        f"{v + '/' + g:>18}" for v, _ in variants for g in gcc_cols))
    for name in gccbench.KERNEL_ORDER:
        row = results[name]
        cells = ""
        for _, key in variants:
            for g in gcc_cols:
                cells += f"{row[key] / row[g]:>17.2f}x"
        print(f"{name:<11}{cells}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
