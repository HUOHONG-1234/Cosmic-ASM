"""v14: shared helpers for the native golden test suite.

All execution goes through the native toolchain in ``native/build``
(cosmic / cosmicc / cosmicvm / cosp). No Python interpreter is involved.
"""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NATIVE_DIR = Path(os.environ.get("COSMIC_NATIVE_DIR", ROOT / "native" / "build"))
SUFFIX = ".exe" if os.name == "nt" else ""


def _tool(name: str) -> Path:
    return NATIVE_DIR / f"{name}{SUFFIX}"


COSMIC = _tool("cosmic")
COSMICC = _tool("cosmicc")
COSMICVM = _tool("cosmicvm")
COSP = _tool("cosp")


def require_tools(*tools: Path) -> None:
    import pytest

    missing = [str(t) for t in tools if not t.is_file()]
    if missing:
        pytest.skip("native toolchain not built: " + ", ".join(missing))


def run_cmd(cmd: list[str], *, cwd: Path | None = None, timeout: int = 60, env: dict | None = None,
            stdin_text: str | None = None) -> subprocess.CompletedProcess:
    e = dict(os.environ)
    if env:
        e.update(env)
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        cwd=str(cwd or ROOT),
        timeout=timeout,
        env=e,
        input=stdin_text,
    )


def run_source(source: str, *, args: tuple[str, ...] | list[str] = (), opt: int | None = None,
               jit: bool = True, extra: list[str] | None = None, tmp_path: Path,
               name: str = "prog.cos", timeout: int = 60, env: dict | None = None) -> subprocess.CompletedProcess:
    """Compile + run a source snippet via `cosmic run` (cache disabled)."""
    require_tools(COSMIC)
    path = Path(tmp_path) / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(source, encoding="utf-8")
    cmd = [str(COSMIC), "run", "--no-cache"]
    if opt is not None:
        cmd.append(f"-O{opt}")
    if not jit:
        cmd.append("--no-jit")
    if extra:
        cmd.extend(extra)
    cmd.append(str(path))
    if args:
        cmd.append("--")
        cmd.extend(str(a) for a in args)
    return run_cmd(cmd, timeout=timeout, env=env)


def run_file(path: Path, *, args: tuple[str, ...] | list[str] = (), opt: int | None = None,
             jit: bool = True, extra: list[str] | None = None, timeout: int = 60,
             env: dict | None = None) -> subprocess.CompletedProcess:
    """Run an existing source file via `cosmic run`."""
    require_tools(COSMIC)
    cmd = [str(COSMIC), "run", "--no-cache"]
    if opt is not None:
        cmd.append(f"-O{opt}")
    if not jit:
        cmd.append("--no-jit")
    if extra:
        cmd.extend(extra)
    cmd.append(str(path))
    if args:
        cmd.append("--")
        cmd.extend(str(a) for a in args)
    return run_cmd(cmd, timeout=timeout, env=env)


def compile_source(source: str, *, opt: int = 0, tmp_path: Path, name: str = "prog.cos") -> bytes:
    """Compile source to CBC1 bytes with cosmicc at the given optimisation level."""
    require_tools(COSMICC)
    src = Path(tmp_path) / name
    out = Path(tmp_path) / (name + f".o{opt}.cbc")
    src.write_text(source, encoding="utf-8")
    r = run_cmd([str(COSMICC), f"-O{opt}", str(src), "-o", str(out)])
    if r.returncode != 0:
        raise AssertionError(f"cosmicc -O{opt} failed: {r.stderr}")
    return out.read_bytes()


def check_opt(source: str, *, tmp_path: Path, args: tuple[str, ...] | list[str] = (),
              name: str = "prog.cos", timeout: int = 60,
              levels: tuple[int, ...] = (0, 2)) -> subprocess.CompletedProcess:
    """Run the same program at several optimisation levels and assert identical stdout + exit code."""
    results = []
    for lv in levels:
        r = run_source(source, args=args, opt=lv, tmp_path=tmp_path, name=name, timeout=timeout)
        results.append((lv, r))
    base_lv, base = results[0]
    for lv, r in results[1:]:
        if (r.returncode, r.stdout) != (base.returncode, base.stdout):
            raise AssertionError(
                f"-O{lv} differs from -O{base_lv}:\n"
                f"  -O{base_lv}: rc={base.returncode} stdout={base.stdout!r} stderr={base.stderr!r}\n"
                f"  -O{lv}: rc={r.returncode} stdout={r.stdout!r} stderr={r.stderr!r}"
            )
    return base
