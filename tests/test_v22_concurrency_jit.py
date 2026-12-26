"""v22.3: task workers must inherit the JIT configuration of the parent VM.

Before v22.3 a worker VM was created by ``vm_load`` with ``w->jit == NULL``, so
every task ran in the interpreter (hundreds of times slower than the JIT for
numeric loops).  ``task_worker_exec`` now calls ``vm_jit_clone_config``.
"""

from __future__ import annotations

from pathlib import Path

from native_support import run_source, require_tools, COSMIC

# A plain counting loop the numeric loop compiler handles; 40M iterations is
# ~15 ms in the JIT and ~6 s interpreted, which keeps the test quick.
SRC = """#%math = int64
function work(n)
{
    let s = 0
    let i = 0
    while (i < n)
    {
        set s = s + i
        set i = i + 1
    }
    return s
}
var n = 40000000
var t0 = monotonic_ms()
var r = work(n)
var t1 = monotonic_ms()
var u0 = monotonic_ms()
var id = task_start("work", n)
var rr = task_wait(id)
var u1 = monotonic_ms()
print(r)
print(rr)
print(t1 - t0)
print(u1 - u0)
"""


def _run(tmp_path: Path, name: str, *, jit: bool) -> tuple[int, int, int, int]:
    r = run_source(SRC, opt=2, jit=jit, extra=["--jit-threshold", "1"], tmp_path=tmp_path, name=name,
                   timeout=240)
    assert r.returncode == 0, r.stderr
    lines = [ln.strip() for ln in r.stdout.splitlines() if ln.strip()]
    assert len(lines) == 4, r.stdout
    main_res, task_res = int(lines[0]), int(lines[1])
    return main_res, task_res, int(lines[2]), int(lines[3])


def test_task_worker_result_matches_main(tmp_path: Path) -> None:
    require_tools(COSMIC)
    main_res, task_res, _, _ = _run(tmp_path, "worker_jit.cos", jit=True)
    assert main_res == task_res == 40_000_000 * 39_999_999 // 2


def test_task_worker_uses_jit(tmp_path: Path) -> None:
    require_tools(COSMIC)
    _, _, main_ms, worker_ms = _run(tmp_path, "worker_timing.cos", jit=True)
    # The interpreter baseline for the very same source (measured, not assumed).
    _, _, interp_ms, interp_worker_ms = _run(tmp_path, "worker_timing_interp.cos", jit=False)
    assert worker_ms < main_ms * 20 + 50, (main_ms, worker_ms)
    # A JIT worker must be orders of magnitude faster than the interpreter.
    assert worker_ms * 10 < interp_worker_ms, (main_ms, worker_ms, interp_ms, interp_worker_ms)


def test_task_parallel_scaling_with_jit(tmp_path: Path) -> None:
    require_tools(COSMIC)
    src = SRC.replace("var n = 40000000", "var n = 200000000") + """
var w0 = monotonic_ms()
var a = task_start("work", n)
var b = task_start("work", n)
var ra = task_wait(a)
var rb = task_wait(b)
var w1 = monotonic_ms()
print(ra + rb)
print(w1 - w0)
"""
    r = run_source(src, opt=2, jit=True, extra=["--jit-threshold", "1"], tmp_path=tmp_path,
                   name="worker_parallel.cos", timeout=240)
    assert r.returncode == 0, r.stderr
    lines = [ln.strip() for ln in r.stdout.splitlines() if ln.strip()]
    assert int(lines[0]) == 200_000_000 * 199_999_999 // 2
    assert int(lines[4]) == 2 * 200_000_000 * 199_999_999 // 2
    serial_ms = int(lines[2])
    parallel_ms = int(lines[5])
    # two JIT workers on two cores should not be ~2x the serial time
    assert parallel_ms < serial_ms * 2.5, (serial_ms, parallel_ms)
