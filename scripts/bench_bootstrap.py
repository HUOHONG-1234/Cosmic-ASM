#!/usr/bin/env python3
"""v14 (T3): bootstrap compiler self-compile benchmark.

Steps (each in a temporary directory):
  1. stage0 cosmicc builds stage1.cbc from native/front/asm/cosmicc.cos
  2. stage1 self-compiles with -O0   -> stage1_o0.cbc
  3. stage1 self-compiles with -O2   -> stage1o.cbc
  4. stage1o self-compiles with -O2  -> stage2o.cbc (fixed point check)

Reports wall-clock milliseconds and byte sizes; with --stats also prints the
compiler's own [stats] phase lines. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ASM = ROOT / "native" / "front" / "asm" / "cosmicc.cos"


def tool(native_dir: Path, name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    return native_dir / f"{name}{suffix}"


def parse_stats(stderr: str) -> dict[str, float]:
    out: dict[str, float] = {}
    for line in stderr.splitlines():
        line = line.strip()
        if line.startswith("[stats]"):
            # [stats] key: 123 ms
            rest = line[len("[stats]"):].strip()
            if ":" in rest:
                k, v = rest.split(":", 1)
                try:
                    out[k.strip()] = float(v.strip().split()[0])
                except (ValueError, IndexError):
                    pass
    return out


def run_timed(cmd: list[str], stats: bool) -> tuple[int, float, dict[str, float], str]:
    t0 = time.perf_counter()
    r = subprocess.run(cmd, capture_output=True, cwd=ROOT)
    ms = (time.perf_counter() - t0) * 1000.0
    err = r.stderr.decode("utf-8", "replace")
    return r.returncode, ms, (parse_stats(err) if stats else {}), err


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--native-dir", default=str(ROOT / "native" / "build"))
    ap.add_argument("--repeat", type=int, default=1)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--stats", action="store_true", help="pass --stats to the compilers")
    ap.add_argument("--skip-fixed-point", action="store_true")
    ap.add_argument("--quick", action="store_true", help="only time one small corpus compile per level")
    args = ap.parse_args()

    native_dir = Path(args.native_dir).resolve()
    cosmicc = tool(native_dir, "cosmicc")
    cosmicvm = tool(native_dir, "cosmicvm")
    for t in (cosmicc, cosmicvm):
        if not t.is_file():
            print(f"missing tool: {t}", file=sys.stderr)
            return 2

    report = {"runs": []}
    with tempfile.TemporaryDirectory(prefix="bench_bootstrap_") as td:
        tmp = Path(td)
        for rep in range(max(1, args.repeat)):
            entry: dict[str, dict] = {}
            stage1 = tmp / "stage1.cbc"
            cmd = [str(cosmicc), str(ASM), "-o", str(stage1)]
            if args.stats:
                cmd.append("--stats")
            rc, ms, st, err = run_timed(cmd, args.stats)
            entry["stage0_build_stage1"] = {"rc": rc, "ms": round(ms, 1), "bytes": stage1.stat().st_size if stage1.is_file() else 0, "stats": st}
            if rc != 0:
                print(err, file=sys.stderr)
                print("stage0 build failed", file=sys.stderr)
                return 1

            if args.quick:
                corpus = ROOT / "examples" / "demo.cos"
            else:
                corpus = ASM
            for name, level, target in (("stage1_self_o0", 0, tmp / "stage1_o0.cbc"),
                                         ("stage1_self_o2", 2, tmp / "stage1o.cbc")):
                cmd = [str(cosmicvm), str(stage1), "--", f"-O{level}", str(corpus), "-o", str(target)]
                if args.stats:
                    cmd.append("--stats")
                rc, ms, st, err = run_timed(cmd, args.stats)
                entry[name] = {"rc": rc, "ms": round(ms, 1), "bytes": target.stat().st_size if target.is_file() else 0, "stats": st}
                if rc != 0:
                    print(err, file=sys.stderr)
                    print(f"{name} failed", file=sys.stderr)
                    return 1
            if not args.quick and not args.skip_fixed_point and entry["stage1_self_o2"]["rc"] == 0:
                stage1o = tmp / "stage1o.cbc"
                stage2o = tmp / "stage2o.cbc"
                cmd = [str(cosmicvm), str(stage1o), "--", "-O2", str(ASM), "-o", str(stage2o)]
                if args.stats:
                    cmd.append("--stats")
                rc, ms, st, err = run_timed(cmd, args.stats)
                same = rc == 0 and stage2o.is_file() and stage2o.read_bytes() == stage1o.read_bytes()
                entry["stage1o_self_o2"] = {"rc": rc, "ms": round(ms, 1), "bytes": stage2o.stat().st_size if stage2o.is_file() else 0, "stats": st, "fixed_point": same}
                if rc != 0:
                    print(err, file=sys.stderr)
                    return 1
            report["runs"].append(entry)

    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(f"bootstrap benchmark ({sys.platform}, repeat={args.repeat}, quick={args.quick}):")
        for i, entry in enumerate(report["runs"]):
            print(f" run {i + 1}:")
            for k, v in entry.items():
                extra = ""
                if "fixed_point" in v:
                    extra = f" fixed_point={v['fixed_point']}"
                print(f"  {k:22s} rc={v['rc']} {v['ms']:9.1f} ms  {v['bytes']} B{extra}")
                if args.stats and v.get("stats"):
                    print("    " + ", ".join(f"{sk}={sv:.0f}ms" for sk, sv in v["stats"].items()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
