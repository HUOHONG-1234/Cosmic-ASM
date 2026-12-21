"""v12 (Tabby Cat) startup benchmark: in-process time-to-first-instruction.

The v12 startup goal is measured **in-process**: from the entry of our own
``main`` (or the AOT entry stub) to the first user instruction.  Process
creation on Windows costs 13-23 ms no matter what we do, so process wall time
is reported only as a reference next to a ``cmd /c exit`` and a gcc hello-world
baseline.

Measured paths:

* ``cosmic run tiny.cos``      - CBC1 cache hit (bytecode loaded, no compile)
* ``cosmic run --no-cache``    - cold front-end compile (reported separately)
* ``cosmicvm tiny.cbc``        - raw bytecode VM
* ``tiny.exe``                 - x64 AOT executable (full syntax, embedded runtime)

Each binary self-reports via ``--boot-trace`` or ``COSMIC_BOOT_TRACE=1`` and we
take the median ``entry -> first_insn`` delta.  The run fails if any of the
three steady-state paths is not below ``--budget-ms`` (default 1.0 ms).

Usage::

    python scripts/bench_startup.py
    python scripts/bench_startup.py --repeat 9 --json
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]

TINY = 'push ({x} = {"1"})\nprint (<{x}>)\n'
_MARK = re.compile(r"(\w+)=([0-9.]+)ms")


def _boot_trace(proc: subprocess.CompletedProcess) -> dict[str, float]:
    marks: dict[str, float] = {}
    stderr = proc.stderr.decode("utf-8", "replace")
    for line in stderr.splitlines():
        if not line.startswith("[boot]"):
            continue
        for name, value in _MARK.findall(line):
            marks.setdefault(name, float(value))
    return marks


def _self_reported(cmd: list[str], env: dict[str, str], repeat: int) -> tuple[list[float], str]:
    samples: list[float] = []
    output = ""
    for _ in range(repeat):
        proc = subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, env=env, timeout=120)
        if proc.returncode != 0:
            raise SystemExit(f"bench_startup: {' '.join(cmd)} failed\n"
                             f"{proc.stderr.decode('utf-8', 'replace')}")
        marks = _boot_trace(proc)
        if "first_insn" not in marks or "entry" not in marks:
            raise SystemExit(f"bench_startup: no boot trace from {' '.join(cmd)}\n"
                             f"{proc.stderr.decode('utf-8', 'replace')}")
        samples.append(marks["first_insn"] - marks["entry"])
        output = proc.stdout.decode("utf-8", "replace").replace("\r\n", "\n").strip()
    return samples, output


def _wall(cmd: list[str], env: dict[str, str], repeat: int) -> list[float]:
    samples: list[float] = []
    for _ in range(repeat):
        start = time.perf_counter()
        proc = subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, env=env, timeout=120)
        samples.append((time.perf_counter() - start) * 1000.0)
        if proc.returncode != 0:
            raise SystemExit(f"bench_startup: {' '.join(cmd)} failed")
    return samples


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="v12 in-process startup benchmark")
    parser.add_argument("--repeat", type=int, default=7)
    parser.add_argument("--budget-ms", type=float, default=1.0)
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    native = Path(args.native_dir)
    suffix = ".exe" if sys.platform == "win32" else ""
    cosmic = native / f"cosmic{suffix}"
    cosmicvm = native / f"cosmicvm{suffix}"
    for tool in (cosmic, cosmicvm):
        if not tool.is_file():
            print(f"bench_startup: missing {tool}", file=sys.stderr)
            return 2

    trace_env = dict(os.environ, COSMIC_BOOT_TRACE="1")
    report: dict[str, object] = {}
    failures: list[str] = []

    with tempfile.TemporaryDirectory(prefix="cosmic-boot-") as temporary:
        source = Path(temporary) / "tiny.cos"
        source.write_text(TINY, encoding="utf-8")
        bytecode = Path(temporary) / "tiny.cbc"
        exe = Path(temporary) / f"tiny{suffix}"

        for cmd in ((str(cosmic), "build", str(source), "-o", str(bytecode)),
                    (str(cosmic), "build", "--x64", str(source), "-o", str(exe))):
            built = subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=300)
            if built.returncode != 0:
                print(built.stderr.decode("utf-8", "replace"), file=sys.stderr)
                return 1

        # warm the bytecode cache for the large example so that path is a steady-state hit
        large = _REPO_ROOT / "examples" / "sha256.cos"
        subprocess.run([str(cosmic), "run", str(source)], capture_output=True, cwd=_REPO_ROOT,
                       timeout=300, check=True)
        subprocess.run([str(cosmic), "run", str(large)], capture_output=True, cwd=_REPO_ROOT,
                       timeout=600, check=True)

        cases = {
            "cosmic run (tiny)": [str(cosmic), "run", str(source), "--boot-trace"],
            "cosmic run (sha256, cached)": [str(cosmic), "run", str(large), "--boot-trace"],
            "cosmicvm (tiny.cbc)": [str(cosmicvm), str(bytecode), "--boot-trace"],
            "x64 AOT exe (tiny)": [str(exe)],
        }
        for label, cmd in cases.items():
            samples, output = _self_reported(cmd, trace_env, args.repeat)
            median = statistics.median(samples)
            report[label] = {"median_ms": round(median, 4), "min_ms": round(min(samples), 4),
                             "max_ms": round(max(samples), 4), "stdout": output}
            if median >= args.budget_ms:
                failures.append(f"{label}: {median:.3f} ms >= {args.budget_ms} ms")

        # cold path is informational: first compile of a source, no cache involved
        cold, _ = _self_reported([str(cosmic), "run", str(source), "--no-cache", "--boot-trace"],
                                 trace_env, max(3, args.repeat // 2))
        report["cosmic run (cold compile)"] = {"median_ms": round(statistics.median(cold), 4)}

        walls = {
            "cmd exit": ["cmd", "/c", "exit"] if sys.platform == "win32" else ["true"],
            "cosmic run (tiny)": [str(cosmic), "run", str(source)],
            "cosmic run (sha256)": [str(cosmic), "run", str(large)],
            "cosmicvm (tiny.cbc)": [str(cosmicvm), str(bytecode)],
            "x64 AOT exe (tiny)": [str(exe)],
        }
        gcc = shutil.which("gcc")
        if gcc:
            hello_src = Path(temporary) / "hello.c"
            hello_src.write_text('#include <stdio.h>\nint main(void){puts("hi");return 0;}\n',
                                 encoding="utf-8")
            hello = Path(temporary) / f"hello{suffix}"
            if subprocess.run([gcc, "-O2", str(hello_src), "-o", str(hello)],
                              capture_output=True, cwd=_REPO_ROOT, timeout=300).returncode == 0:
                walls["gcc hello"] = [str(hello)]
        report["process_wall_ms"] = {
            label: round(statistics.median(_wall(cmd, dict(os.environ), max(5, args.repeat))), 2)
            for label, cmd in walls.items()
        }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"in-process entry -> first instruction (budget {args.budget_ms} ms, repeat {args.repeat})")
        for label in ("cosmic run (tiny)", "cosmic run (sha256, cached)",
                      "cosmicvm (tiny.cbc)", "x64 AOT exe (tiny)"):
            entry = report[label]
            print(f"  {label:<24} {entry['median_ms']:.3f} ms  "
                  f"(min {entry['min_ms']:.3f}, max {entry['max_ms']:.3f})")
        print(f"  {'cosmic run (cold compile)':<24} "
              f"{report['cosmic run (cold compile)']['median_ms']:.3f} ms  (informational)")
        print("process wall time (includes OS process creation, informational)")
        for label, value in report["process_wall_ms"].items():
            print(f"  {label:<24} {value:.2f} ms")

    if failures:
        print("bench_startup: FAILED", file=sys.stderr)
        for item in failures:
            print(f"  {item}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
