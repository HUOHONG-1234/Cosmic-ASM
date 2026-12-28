#!/usr/bin/env python3
"""v23.4: BigInt benchmark vs GMP (gmpy2) and CPython int.

Times the language-level bigint builtins and operators in Cosmic
(`#%math = bigint`, cpu_cycles() around a rep loop) and compares against
gmpy2 (GMP) and Python ints on the same inputs.

Usage:
  python scripts/bench_bigint.py [--sizes 1000,5000,20000,80000] [--reps N] [--json out.json]
"""
from __future__ import annotations

import argparse
import json
import os
import random
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def _find_cosmic() -> Path:
    env = os.environ.get("COSMIC_NATIVE_DIR")
    base = Path(env) if env else ROOT / "native" / "build"
    exe = base / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not exe.is_file():
        raise SystemExit(f"cosmic binary not found: {exe}")
    return exe


def _run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, cwd=ROOT, **kw)


def _calibrate_tsc(cosmic: Path, tmp: Path) -> float:
    """TSC MHz via two sleeps: cycles between sleep windows / elapsed seconds."""
    src = tmp / "calib.cos"
    src.write_text(
        "let t0 = cpu_cycles()\n"
        "sleep(0.12)\n"
        "let t1 = cpu_cycles()\n"
        "sleep(0.32)\n"
        "let t2 = cpu_cycles()\n"
        "print(t1 - t0)\n"
        "print(t2 - t1)\n",
        encoding="utf-8",
    )
    r = _run([cosmic, "run", src])
    if r.returncode != 0:
        return 2904.0
    try:
        c1, c2 = [int(x) for x in r.stdout.split()[:2]]
    except Exception:
        return 2904.0
    # c1 spans ~0.12s, c2 spans ~0.32s -> difference is ~0.20s of TSC ticks
    dt = 0.20
    mhz = (c2 - c1) / dt / 1e6
    if not (200.0 < mhz < 20000.0):
        return 2904.0
    return mhz


def _cosmic_times(cosmic: Path, tmp: Path, a: int, b: int, digits: int, reps: int, tsc_mhz: float):
    ha = format(a, "x")
    hb = format(b, "x")
    sa = str(a)
    src = tmp / "bench.cos"
    # each line: (label, setup statements, expression)
    ops = [
        ("sqr", "let a = unhex(\"%s\")" % ha, "a * a"),
        ("mul", "let a = unhex(\"%s\")\n    let b = unhex(\"%s\")" % (ha, hb), "a * b"),
        ("div", "let a = unhex(\"%s\")\n    let b = unhex(\"%s\")" % (ha, hb), "a // b"),
        ("mod", "let a = unhex(\"%s\")\n    let b = unhex(\"%s\")" % (ha, hb), "a % b"),
        ("pow7", "let a = unhex(\"%s\")" % ha, "a ** 7"),
        ("and", "let a = unhex(\"%s\")\n    let b = unhex(\"%s\")" % (ha, hb), "a & b"),
        ("shl1000", "let a = unhex(\"%s\")" % ha, "a << 1000"),
        ("to_str", "let a = unhex(\"%s\")\n    let s = to_text(a)" % ha, "to_number(s)"),
        ("to_hex", "let a = unhex(\"%s\")\n    let s = hex(a)" % ha, "unhex(s)"),
    ]
    body = []
    for label, setup, expr in ops:
        body.append(
            "    %s\n"
            "    let t0_%s = cpu_cycles()\n"
            "    let i_%s = 0\n"
            "    let r_%s = 0\n"
            "    while (i_%s < %d)\n"
            "    {\n"
            "        set r_%s = %s\n"
            "        set i_%s = i_%s + 1\n"
            "    }\n"
            "    let t1_%s = cpu_cycles()\n"
            "    print(t1_%s - t0_%s)\n"
            % (setup, label, label, label, label, reps, label, expr, label, label, label, label, label)
        )
    src.write_text(
        "#%math = bigint\nfunction main()\n{\n" + "".join(body) + "    return 0\n}\nmain()\n",
        encoding="utf-8",
    )
    r = _run([cosmic, "run", src])
    if r.returncode != 0:
        raise RuntimeError(f"cosmic bench failed: {r.stderr[:400]}")
    vals = [int(x) for x in r.stdout.split()]
    out = {}
    for (label, _, _), cyc in zip(ops, vals):
        out[label] = cyc / reps / tsc_mhz  # microseconds per op
    # factorial / comb measured separately (not per digit size)
    return out


def _cosmic_extra(cosmic: Path, tmp: Path, tsc_mhz: float):
    src = tmp / "bench_extra.cos"
    src.write_text(
        "#%math = bigint\nfunction main()\n{\n"
        "    let t0 = cpu_cycles()\n"
        "    let f = factorial(20000)\n"
        "    let t1 = cpu_cycles()\n"
        "    print(t1 - t0)\n"
        "    let t2 = cpu_cycles()\n"
        "    let c = comb(50000, 20000)\n"
        "    let t3 = cpu_cycles()\n"
        "    print(t3 - t2)\n"
        "    print(strlen(to_text(f)) > 0)\n"
        "    print(strlen(to_text(c)) > 0)\n"
        "    return 0\n}\nmain()\n",
        encoding="utf-8",
    )
    r = _run([cosmic, "run", src])
    if r.returncode != 0:
        raise RuntimeError(f"cosmic extra bench failed: {r.stderr[:400]}")
    cyc = [int(x) for x in r.stdout.split()[:2]]
    return {"factorial(20000)": cyc[0] / tsc_mhz, "comb(50000,20000)": cyc[1] / tsc_mhz}


def _best(fn, reps: int, rounds: int = 3) -> float:
    best = None
    for _ in range(rounds):
        t0 = time.perf_counter()
        for _ in range(reps):
            fn()
        dt = (time.perf_counter() - t0) * 1e6 / reps
        if best is None or dt < best:
            best = dt
    return best


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--sizes", default="1000,5000,20000,80000", help="operand sizes in decimal digits")
    ap.add_argument("--reps", type=int, default=0, help="repetitions per op (0 = auto)")
    ap.add_argument("--json", default="", help="write results as JSON")
    ap.add_argument("--skip-extra", action="store_true", help="skip factorial/comb")
    args = ap.parse_args()

    cosmic = _find_cosmic()
    tmp = ROOT / "native" / "build" / "_bigint_bench_tmp"
    tmp.mkdir(parents=True, exist_ok=True)

    try:
        import gmpy2  # type: ignore
    except Exception:
        gmpy2 = None
    try:
        sys.set_int_max_str_digits(0)
    except Exception:
        pass

    tsc_mhz = _calibrate_tsc(cosmic, tmp)
    print(f"cosmic: {cosmic}   TSC ~{tsc_mhz:.0f} MHz   gmpy2: {'yes' if gmpy2 else 'no'}")

    results = {"tsc_mhz": tsc_mhz, "rows": [], "extra": {}}
    rnd = random.Random(12345)
    sizes = [int(x) for x in args.sizes.split(",") if x.strip()]
    op_names = ["sqr", "mul", "div", "mod", "pow7", "and", "shl1000", "to_str", "to_hex"]
    print(f"{'op':8s} {'digits':>8s} {'cosmic_us':>12s} {'gmp_us':>12s} {'py_us':>12s} {'cosmic/gmp':>10s}")
    for digits in sizes:
        a = rnd.randrange(10 ** (digits - 1), 10 ** digits)
        b = rnd.randrange(10 ** (digits // 2), 10 ** (digits // 2 + 1))
        reps = args.reps or max(1, min(50, 40000 // digits))
        cb = _cosmic_times(cosmic, tmp, a, b, digits, reps, tsc_mhz)
        ga = gmpy2.mpz(a) if gmpy2 else None
        gb = gmpy2.mpz(b) if gmpy2 else None
        gfun = {
            "sqr": lambda: ga * ga,
            "mul": lambda: ga * gb,
            "div": lambda: ga // gb,
            "mod": lambda: ga % gb,
            "pow7": lambda: ga ** 7,
            "and": lambda: ga & gb,
            "shl1000": lambda: ga << 1000,
            "to_str": lambda: str(ga),
            "to_hex": lambda: gmpy2.digits(ga, 16),
        } if gmpy2 else {}
        pfun = {
            "sqr": lambda: a * a,
            "mul": lambda: a * b,
            "div": lambda: a // b,
            "mod": lambda: a % b,
            "pow7": lambda: a ** 7,
            "and": lambda: a & b,
            "shl1000": lambda: a << 1000,
            "to_str": lambda: str(a),
            "to_hex": lambda: format(a, "x"),
        }
        greps = args.reps or max(2, min(200, 40000 // digits))
        for name in op_names:
            g = _best(gfun[name], greps) if gmpy2 else float("nan")
            p = _best(pfun[name], greps)
            c = cb[name]
            ratio = c / g if gmpy2 and g > 0 else float("nan")
            results["rows"].append(
                {"op": name, "digits": digits, "cosmic_us": c, "gmp_us": g, "py_us": p, "cosmic_gmp": ratio}
            )
            print(f"{name:8s} {digits:8d} {c:12.2f} {g:12.2f} {p:12.2f} {ratio:9.2f}x")

    if not args.skip_extra:
        ex = _cosmic_extra(cosmic, tmp, tsc_mhz)
        if gmpy2:
            ex["factorial(20000)_gmp_us"] = _best(lambda: gmpy2.fac(20000), 3, 2)
            ex["comb(50000,20000)_gmp_us"] = _best(lambda: gmpy2.comb(50000, 20000), 3, 2)
        results["extra"] = ex
        print("extra:", {k: round(v, 1) for k, v in ex.items()})

    if args.json:
        Path(args.json).write_text(json.dumps(results, indent=2), encoding="utf-8")
    # leave the temp dir behind only if debugging
    for f in tmp.glob("*.cos"):
        try:
            f.unlink()
        except OSError:
            pass
    try:
        tmp.rmdir()
    except OSError:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
