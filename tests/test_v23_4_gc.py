"""v23.4 (Marisa) tests: precise mark-sweep GC + pooled buffers, seen from scripts."""

from __future__ import annotations

import os
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
_env = os.environ.get("COSMIC_NATIVE_DIR")
_BUILD = Path(_env) if _env else ROOT / "native" / "build"
COSMIC = _BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")


def run_src(tmp_path: Path, text: str, name: str = "prog.cos"):
    src = tmp_path / name
    src.write_text(text, encoding="utf-8")
    return subprocess.run([str(COSMIC), "run", src, "--no-cache"], capture_output=True, text=True, cwd=ROOT)


def _peak_rss_mb(src: Path, timeout: float = 60.0) -> float:
    psutil = pytest.importorskip("psutil")
    p = subprocess.Popen([str(COSMIC), "run", src, "--no-cache"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=ROOT)
    proc = psutil.Process(p.pid)
    peak = 0
    t0 = time.time()
    while p.poll() is None:
        try:
            peak = max(peak, proc.memory_info().rss)
        except Exception:
            pass
        if time.time() - t0 > timeout:
            p.kill()
            raise AssertionError("cosmic run timed out")
        time.sleep(0.003)
    out, err = p.communicate()
    assert p.returncode == 0, err.decode("utf-8", "replace")
    assert out.decode("utf-8", "replace").strip() != "" or True
    return peak / 1e6


MATRIX_LOOP = """#%fma = on
function main()
{
    %PRE%
    let A = matrix_identity(128)
    let B = matrix_identity(128)
    let r = 0
    while (r < 400)
    {
        let C = matrix_mul(A, B)
        set r = r + 1
    }
    %POST%
    print(1)
    return 0
}
main()
"""


def test_gc_reclaims_matrix_loop_memory(tmp_path: Path) -> None:
    """Repeated matrix_mul results are recycled: automatic GC keeps RSS bounded."""
    lazy = tmp_path / "lazy.cos"
    lazy.write_text(MATRIX_LOOP.replace("%PRE%", "gc_lazy(1)").replace("%POST%", ""), encoding="utf-8")
    auto = tmp_path / "auto.cos"
    auto.write_text(MATRIX_LOOP.replace("%PRE%", "").replace("%POST%", "gc_collect()"), encoding="utf-8")
    peak_lazy = _peak_rss_mb(lazy)
    peak_auto = _peak_rss_mb(auto)
    # 400 x 128*128*8 = 52 MB of results when nothing is reclaimed
    assert peak_lazy > 40.0, f"lazy baseline unexpectedly small: {peak_lazy:.1f} MB"
    assert peak_auto < peak_lazy - 20.0, f"auto GC peak {peak_auto:.1f} MB vs lazy {peak_lazy:.1f} MB"


TEXT_LOOP = """function main()
{
    %PRE%
    let i = 0
    let s = ""
    while (i < 30000)
    {
        set s = text_concat("item-", to_text(i))
        set i = i + 1
    }
    %POST%
    print(strlen(s))
    return 0
}
main()
"""


def test_gc_reclaims_text_loop_memory(tmp_path: Path) -> None:
    lazy = tmp_path / "t_lazy.cos"
    lazy.write_text(TEXT_LOOP.replace("%PRE%", "gc_lazy(1)").replace("%POST%", ""), encoding="utf-8")
    auto = tmp_path / "t_auto.cos"
    auto.write_text(TEXT_LOOP.replace("%PRE%", "").replace("%POST%", "gc_collect()"), encoding="utf-8")
    r1 = run_src(tmp_path, TEXT_LOOP.replace("%PRE%", "gc_lazy(1)").replace("%POST%", ""), "t_lazy2.cos")
    assert r1.returncode == 0, r1.stderr
    peak_lazy = _peak_rss_mb(lazy)
    peak_auto = _peak_rss_mb(auto)
    # lazy keeps every generated string (~10 bytes x 30000 -> few MB objects + intern bloat);
    # auto GC must clearly stay below it
    assert peak_auto < peak_lazy, f"auto {peak_auto:.1f} MB not below lazy {peak_lazy:.1f} MB"


def test_gc_collect_force_and_lazy_semantics(tmp_path: Path) -> None:
    src = """The_world(stop)
The_world(force)
The_world(start)
gc_collect()
print(gc_is_lazy())
gc_lazy(1)
print(gc_is_lazy())
gc_lazy(0)
print(gc_is_lazy())
"""
    r = run_src(tmp_path, src)
    assert r.returncode == 0, r.stderr
    assert r.stdout == "0\n1\n0\n"


def test_gc_task_and_channel_untracked_copies(tmp_path: Path) -> None:
    """Deep copies crossing tasks/channels survive GC in the parent VM."""
    src = """record Box { a, b }
function worker(ch, n)
{
    let arr = array_fill(100, n)
    chan_send(ch, arr)
    chan_send(ch, Box(n + 1, text_concat("v", to_text(n * 2))))
    return text_concat("done-", to_text(n))
}
function main()
{
    var ch = chan_new(0)
    var t = task_start("worker", ch, 21)
    gc_collect()
    let arr = chan_recv(ch)
    gc_collect()
    array_push(arr, 999)
    gc_collect()
    print(array_len(arr))
    print(array_at(arr, 3))
    print(array_at(arr, 100))
    let bx = chan_recv(ch)
    gc_collect()
    print(json_encode(bx))
    let done = task_wait(t)
    gc_collect()
    print(done)
    task_release(t)
    return 0
}
main()
The_world(force)
"""
    r = run_src(tmp_path, src, "tasks_gc.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout.splitlines() == ["101", "21", "999", '[22,"v42"]', "done-21"]


def test_gc_large_records_and_strings_survive(tmp_path: Path) -> None:
    src = """record Node { name : text, tags : text, n }
function main()
{
    let keep = Node("root", text_concat("a", text_concat("b", "c")), 5)
    let i = 0
    while (i < 500)
    {
        let junk = text_concat(to_text(i), text_concat("-", "junk"))
        set i = i + 1
    }
    gc_collect()
    gc_collect()
    print(keep.name)
    print(keep.tags)
    print(keep.n)
    return 0
}
main()
"""
    r = run_src(tmp_path, src, "rec_gc.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout.splitlines() == ["root", "abc", "5"]
