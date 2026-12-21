"""v12.3: measure the stage1 optimiser (-O0 / -O1 / -O2) on size, instructions and time.

For every input the script builds `stage1.cbc` (stage0 compiles `cosmicc.cos`), then compiles
the program at each requested optimisation level and reports:

* `bytes`     - bytecode size
* `insns`     - instruction count (from `cosmic dump`)
* `run_ms`    - median wall time of `cosmicvm <cbc>` (only with ``--run``)
* `jit_ms`    - same with ``--jit-stats``; the JIT statistics line is also captured (``--run``)

``--self`` additionally times `stage1` compiling `cosmicc.cos` at each level (minutes!).

Usage::

    python scripts/bench_opt.py
    python scripts/bench_opt.py --examples sha256 nbody sort4
    python scripts/bench_opt.py --run --levels 0,2
    python scripts/bench_opt.py --self --json
"""

from __future__ import annotations

import argparse
import json
import os
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_ASM = _REPO_ROOT / "native" / "front" / "asm" / "cosmicc.cos"
_DEFAULT_PROGRAMS = ["sha256", "nbody", "sort4", "bubble_sort", "miller_rabin", "bitops"]


def _tool(native_dir: Path, name: str) -> Path:
    candidate = native_dir / (f"{name}.exe" if os.name == "nt" else name)
    if not candidate.is_file():
        raise SystemExit(f"bench_opt: missing {candidate}")
    return candidate


def _run(cmd: list[str], cwd: Path | None = None, timeout: int = 900) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, cwd=cwd or _REPO_ROOT, timeout=timeout)


def count_instructions(cosmic: Path, cbc: Path) -> int:
    dump = _run([str(cosmic), "dump", str(cbc)])
    lines = dump.stdout.decode("utf-8", "replace").splitlines()
    return sum(1 for line in lines if ":" in line and not line.startswith("CBC1"))


def compile_at(cosmicvm: Path, stage1: Path, source: Path, level: int, out: Path) -> tuple[bool, str]:
    args = [str(cosmicvm), str(stage1), "--"]
    if level:
        args.append(f"-O{level}")
    args += [str(source), "-o", str(out)]
    proc = _run(args)
    if proc.returncode != 0 or not out.is_file():
        return False, proc.stderr.decode("utf-8", "replace")[:300]
    return True, ""


def median_ms(cosmicvm: Path, cbc: Path, runs: int, extra: list[str] | None = None) -> tuple[float, str]:
    times: list[float] = []
    stat_line = ""
    for _ in range(runs):
        start = time.perf_counter()
        proc = _run([str(cosmicvm), *([] if not extra else extra), str(cbc)])
        times.append((time.perf_counter() - start) * 1000.0)
        err = proc.stderr.decode("utf-8", "replace")
        for line in err.splitlines():
            if "jit" in line.lower():
                stat_line = line.strip()
    return statistics.median(times), stat_line


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="stage1 optimiser benchmark")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--levels", default="0,1,2")
    parser.add_argument("--examples", nargs="*", default=_DEFAULT_PROGRAMS,
                        help="example names (without .cos) or paths")
    parser.add_argument("--run", action="store_true", help="also time execution on the VM/JIT")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--self", dest="self_host", action="store_true",
                        help="time stage1 compiling cosmicc.cos at each level")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    native_dir = Path(args.native_dir).resolve()
    cosmic = _tool(native_dir, "cosmic")
    cosmicc = _tool(native_dir, "cosmicc")
    cosmicvm = _tool(native_dir, "cosmicvm")
    levels = [int(item) for item in args.levels.split(",") if item.strip()]

    programs: list[Path] = []
    for name in args.examples:
        candidate = Path(name)
        if not candidate.is_file():
            candidate = _REPO_ROOT / "examples" / (name if name.endswith(".cos") else f"{name}.cos")
        if candidate.is_file():
            programs.append(candidate.resolve())
        else:
            print(f"bench_opt: skipping unknown example {name}", file=sys.stderr)

    report: dict[str, object] = {"levels": levels, "programs": [], "self": {}}
    with tempfile.TemporaryDirectory(prefix="cosmic-optbench-") as temporary:
        work = Path(temporary)
        stage1 = work / "stage1.cbc"
        build = _run([str(cosmicc), str(_ASM), "-o", str(stage1)])
        if build.returncode != 0 or not stage1.is_file():
            print("bench_opt: stage0 failed to build stage1:", file=sys.stderr)
            print(build.stderr.decode("utf-8", "replace")[:400], file=sys.stderr)
            return 1

        for source in programs:
            entry: dict[str, object] = {"program": source.name, "levels": {}}
            for level in levels:
                out = work / f"{source.stem}.O{level}.cbc"
                ok, err = compile_at(cosmicvm, stage1, source, level, out)
                if not ok:
                    entry["levels"][str(level)] = {"error": err}
                    continue
                item: dict[str, object] = {
                    "bytes": out.stat().st_size,
                    "insns": count_instructions(cosmic, out),
                }
                if args.run:
                    vm_ms, _ = median_ms(cosmicvm, out, args.runs)
                    jit_ms, jit_line = median_ms(cosmicvm, out, args.runs, ["--jit-stats"])
                    item["vm_ms"] = round(vm_ms, 2)
                    item["jit_ms"] = round(jit_ms, 2)
                    if jit_line:
                        item["jit_stats"] = jit_line
                entry["levels"][str(level)] = item
            report["programs"].append(entry)

        if args.self_host:
            for level in levels:
                out = work / f"stage1.O{level}.cbc"
                args_compile = [str(cosmicvm), str(stage1), "--"]
                if level:
                    args_compile.append(f"-O{level}")
                args_compile += [str(_ASM), "-o", str(out)]
                start = time.perf_counter()
                proc = _run(args_compile, timeout=3600)
                seconds = time.perf_counter() - start
                report["self"][str(level)] = {
                    "ok": proc.returncode == 0 and out.is_file(),
                    "seconds": round(seconds, 1),
                    "bytes": out.stat().st_size if out.is_file() else 0,
                }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        for entry in report["programs"]:
            print(entry["program"])
            for level in levels:
                item = entry["levels"].get(str(level), {})
                if "error" in item:
                    print(f"  -O{level}: error: {item['error']}")
                    continue
                line = f"  -O{level}: {item['bytes']:>7} bytes  {item['insns']:>6} insns"
                if "vm_ms" in item:
                    line += f"  vm {item['vm_ms']:>7.1f} ms  jit {item['jit_ms']:>7.1f} ms"
                    if item.get("jit_stats"):
                        line += f"  [{item['jit_stats']}]"
                print(line)
        if report["self"]:
            print("self-compile (stage1 compiling cosmicc.cos):")
            for level, item in report["self"].items():
                print(f"  -O{level}: {'ok' if item['ok'] else 'FAILED'}  {item['seconds']} s  {item['bytes']} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
