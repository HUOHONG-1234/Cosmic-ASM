"""v12 (Tabby Cat) benchmark: CBC1 interpreter vs loop JIT vs x64 AOT executable.

Runs one float64 ``while`` loop (``sum += i`` for ``i`` in ``0..N-1``) through
three execution paths and checks that they all print the same value:

* ``cosmic run --no-jit``  - pure bytecode interpreter
* ``cosmic run --jit``     - hybrid loop JIT (hot loop compiled to x86-64)
* ``cosmic build --x64``   - ahead-of-time compiled standalone win-x64 exe

Usage::

    python scripts/bench_v12.py --iterations 200000 --repeat 3
    python scripts/bench_v12.py --check-only          # correctness only, fast
    python scripts/bench_v12.py --json
"""

from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

TEMPLATE = """\
math_run 0 = ? -float64
if up = (ok) goto (push ({sum} = {(in = up)}))
math_run 0 = ? -float64
if up = (ok) goto (push ({i} = {(in = up)}))
while ({i} < __LIMIT__)
{
    math_run {sum} + {i} = ? -float64
    if up = (ok) goto (push ({sum} = {(in = up)}))
    math_run {i} + 1 = ? -float64
    if up = (ok) goto (push ({i} = {(in = up)}))
}
print (<{sum}>)
print (<{i}>)
"""


def _expected(limit: int) -> str:
    return f"{limit * (limit - 1) // 2}\n{limit}"


def _time_command(cmd: list[str], repeat: int) -> tuple[list[float], str]:
    samples: list[float] = []
    output = ""
    for _ in range(repeat):
        start = time.perf_counter()
        proc = subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=600)
        samples.append(time.perf_counter() - start)
        if proc.returncode != 0:
            raise SystemExit(f"bench failed: {' '.join(cmd)}\n{proc.stderr.decode('utf-8', 'replace')}")
        output = proc.stdout.decode("utf-8", "replace").replace("\r\n", "\n").strip()
    return samples, output


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="v12 interpreter / JIT / AOT benchmark")
    parser.add_argument("--iterations", type=int, default=200000)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--check-only", action="store_true", help="only compare outputs, skip timings")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    native = Path(args.native_dir) / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not native.is_file():
        print(f"bench_v12: native cosmic not found at {native}", file=sys.stderr)
        return 2

    repeat = 1 if args.check_only else args.repeat
    expected = _expected(args.iterations)
    with tempfile.TemporaryDirectory(prefix="cosmic-bench-") as temporary:
        source = Path(temporary) / "loop.cos"
        source.write_text(TEMPLATE.replace("__LIMIT__", str(args.iterations)), encoding="utf-8")
        exe = Path(temporary) / ("loop.exe" if sys.platform == "win32" else "loop")
        build = subprocess.run(
            [str(native), "build", "--x64", str(source), "-o", str(exe)],
            capture_output=True, cwd=_REPO_ROOT, timeout=600,
        )
        if build.returncode != 0:
            print(build.stderr.decode("utf-8", "replace"), file=sys.stderr)
            print("bench_v12: x64 AOT build failed", file=sys.stderr)
            return 1

        interpreter_samples, interpreter_out = _time_command(
            [str(native), "run", str(source), "--no-jit"], repeat)
        jit_samples, jit_out = _time_command(
            [str(native), "run", str(source), "--jit"], repeat)
        aot_samples, aot_out = _time_command([str(exe)], repeat)

    for label, out in (("interpreter", interpreter_out), ("jit", jit_out), ("aot", aot_out)):
        if out != expected:
            print(f"bench_v12: {label} produced {out!r}, expected {expected!r}", file=sys.stderr)
            return 1

    interpreter_median = statistics.median(interpreter_samples)
    jit_median = statistics.median(jit_samples)
    aot_median = statistics.median(aot_samples)
    report = {
        "iterations": args.iterations,
        "repeat": repeat,
        "interpreter_seconds": interpreter_median,
        "jit_seconds": jit_median,
        "aot_seconds": aot_median,
        "jit_speedup": interpreter_median / jit_median if jit_median > 0 else float("inf"),
        "aot_speedup": interpreter_median / aot_median if aot_median > 0 else float("inf"),
    }
    if args.json:
        print(json.dumps(report, indent=2))
    elif args.check_only:
        print(f"iterations: {args.iterations}")
        print(f"all three backends agree on {expected.splitlines()}")
    else:
        print(f"iterations: {args.iterations} (repeat {repeat})")
        print(f"CBC1 interpreter : {interpreter_median:.3f}s")
        print(f"loop JIT         : {jit_median:.3f}s  ({report['jit_speedup']:.2f}x)")
        print(f"x64 AOT          : {aot_median:.3f}s  ({report['aot_speedup']:.2f}x)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
