from __future__ import annotations

import os
from pathlib import Path

from native_support import check_opt, run_source


def test_task_channel_rendezvous_and_atomic(tmp_path: Path) -> None:
    src = """function worker(ch, n)
{
    chan_send(ch, text_concat("v", to_text(n * 2)))
    return n + 1
}
var ch = chan_new(0)
var t = task_start("worker", ch, 21)
print(chan_recv(ch))
print(task_wait(t))
print(task_status(t))
task_release(t)
var counter = atomic_new(0)
function bump(a)
{
    let i = 0
    while (i < 250)
    {
        atomic_add(a, 1)
        set i = i + 1
    }
    return atomic_get(a)
}
var t1 = task_start("bump", counter)
var t2 = task_start("bump", counter)
task_wait(t1)
task_wait(t2)
print(atomic_get(counter))
print(atomic_cas(counter, 500, 9))
print(atomic_get(counter))
"""
    r = check_opt(src, tmp_path=tmp_path, name="tasks.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "v42\n22\ndone\n500\n500\n9\n"


def test_task_cancel_timeout_and_mutex(tmp_path: Path) -> None:
    src = """function nap()
{
    await(5000)
    return 1
}
var t = task_start("nap")
print(is_none(task_wait(t, 20)))
print(task_status(t))
task_cancel(t)
await(100)
print(task_status(t))
task_release(t)
print(task_count())
var m = mutex_new()
mutex_lock(m)
print(mutex_try_lock(m))
mutex_unlock(m)
print(mutex_try_lock(m))
mutex_unlock(m)
mutex_free(m)
"""
    r = run_source(src, tmp_path=tmp_path, name="cancel.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "1"
    assert lines[1] == "running"
    assert lines[2] == "stopped"
    assert lines[3] == "0"
    assert lines[4:6] == ["0", "1"]


def test_task_error_status_and_channel_close(tmp_path: Path) -> None:
    src = """function bad()
{
    return missing_function()
}
var t = task_start("bad")
await(60)
print(task_status(t))
print(strlen(task_error(t)) > 0)
task_release(t)
var ch = chan_new(2)
chan_send(ch, 1)
chan_send(ch, 2)
print(chan_len(ch))
chan_close(ch)
print(chan_recv(ch))
print(chan_recv(ch))
print(is_none(chan_recv(ch)))
"""
    r = run_source(src, tmp_path=tmp_path, name="errors.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "error\n1\n2\n1\n2\n1\n"


def test_task_wait_raises_on_error(tmp_path: Path) -> None:
    src = """function bad()
{
    return missing_function()
}
var t = task_start("bad")
task_wait(t)
"""
    r = run_source(src, tmp_path=tmp_path, name="wait_err.cos")
    assert r.returncode != 0
    assert "task failed" in r.stderr


def test_task_start_missing_function_fails(tmp_path: Path) -> None:
    r = run_source('var t = task_start("nope")\n', tmp_path=tmp_path, name="missing.cos")
    assert r.returncode != 0
    assert "unknown task function" in r.stderr


def test_worker_cannot_call_ui_thread_apis(tmp_path: Path) -> None:
    src = """function bad()
{
    return d2d_open_offscreen(16, 16)
}
var t = task_start("bad")
await(60)
print(task_status(t))
print(contains_text(task_error(t), "main thread"))
task_release(t)
"""
    r = run_source(src, tmp_path=tmp_path, name="thread_guard.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "error\n1\n"


def test_deep_copy_arguments_and_results(tmp_path: Path) -> None:
    src = """function echo(a)
{
    return array_sum(a)
}
var arr = array_fill(4, 3)
var t = task_start("echo", arr)
print(task_wait(t))
print(array_sum(arr))
"""
    r = run_source(src, tmp_path=tmp_path, name="deep.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "12\n12\n"
