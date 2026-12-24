"""v12.3: optimiser bootstrap and fixed point.

Pipeline::

    stage0  (C)      cosmicc cosmicc.cos           -> stage1.cbc      (unoptimised)
    stage1           stage1 -O2 cosmicc.cos        -> stage1o.cbc     (optimised by itself)
    stage1o          stage1o -O2 cosmicc.cos       -> stage2o.cbc     (must equal stage1o)

``stage1o == stage2o`` is the optimiser fixed point: the compiler applies its own -O2
passes to itself and reaches a stable result. The script also reports the byte sizes and
wall-clock times of each step (bootstrap timing).

Usage::

    python scripts/opt_bootstrap.py
    python scripts/opt_bootstrap.py --level 2 --json
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_ASM = _REPO_ROOT / "native" / "front" / "asm" / "cosmicc.cos"


def _tool(native_dir: Path, name: str) -> Path:
    candidate = native_dir / (f"{name}.exe" if os.name == "nt" else name)
    if not candidate.is_file():
        raise SystemExit(f"opt_bootstrap: missing {candidate}")
    return candidate


def _run(cmd: list[str], timeout: int = 3600) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=timeout)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="stage1 optimiser bootstrap / fixed point")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--level", type=int, default=2, choices=(1, 2, 3))
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    native_dir = Path(args.native_dir).resolve()
    cosmicc = _tool(native_dir, "cosmicc")
    cosmicvm = _tool(native_dir, "cosmicvm")

    report: dict[str, object] = {"level": args.level, "steps": {}, "ok": False}
    with tempfile.TemporaryDirectory(prefix="cosmic-optboot-") as temporary:
        work = Path(temporary)

        stage1 = work / "stage1.cbc"
        proc = _run([str(cosmicc), str(_ASM), "-o", str(stage1)])
        if proc.returncode != 0 or not stage1.is_file():
            print("opt_bootstrap: stage0 could not build stage1", file=sys.stderr)
            print(proc.stderr.decode("utf-8", "replace")[:400], file=sys.stderr)
            return 1
        report["steps"]["stage0"] = {"bytes": stage1.stat().st_size}

        stage1o = work / "stage1o.cbc"
        start = time.perf_counter()
        proc = _run([str(cosmicvm), str(stage1), "--", f"-O{args.level}", str(_ASM), "-o", str(stage1o)])
        seconds = time.perf_counter() - start
        if proc.returncode != 0 or not stage1o.is_file():
            print("opt_bootstrap: stage1 -O%d failed" % args.level, file=sys.stderr)
            print(proc.stderr.decode("utf-8", "replace")[:400], file=sys.stderr)
            return 1
        report["steps"]["stage1_opt"] = {"bytes": stage1o.stat().st_size, "seconds": round(seconds, 1)}

        stage2o = work / "stage2o.cbc"
        start = time.perf_counter()
        proc = _run([str(cosmicvm), str(stage1o), "--", f"-O{args.level}", str(_ASM), "-o", str(stage2o)])
        seconds2 = time.perf_counter() - start
        if proc.returncode != 0 or not stage2o.is_file():
            print("opt_bootstrap: stage1o -O%d failed" % args.level, file=sys.stderr)
            print(proc.stderr.decode("utf-8", "replace")[:400], file=sys.stderr)
            return 1
        same = stage1o.read_bytes() == stage2o.read_bytes()
        report["steps"]["stage2_opt"] = {"bytes": stage2o.stat().st_size, "seconds": round(seconds2, 1)}
        report["fixed_point"] = same
        report["ok"] = same

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        s1 = report["steps"]["stage0"]["bytes"]
        o1 = report["steps"]["stage1_opt"]
        o2 = report["steps"]["stage2_opt"]
        print(f"stage1 (unoptimised by stage0): {s1} bytes")
        print(f"stage1 -O{args.level}: {o1['bytes']} bytes in {o1['seconds']} s")
        print(f"stage1o -O{args.level}: {o2['bytes']} bytes in {o2['seconds']} s")
        print(f"fixed point stage1o == stage2o: {'yes' if report['fixed_point'] else 'NO'}")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
