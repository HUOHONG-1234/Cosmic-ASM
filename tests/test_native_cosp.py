"""v14 (T5): native cosp package manager CLI tests (migrated from test_cosp.py).

Drives native/build/cosp(.exe) and the `cosmic pkg` bridge in temporary
directories; no network access is used.
"""

from __future__ import annotations

import json

from native_support import COSMIC, COSP, require_tools, run_cmd


def _cosp(args, cwd):
    require_tools(COSP)
    return run_cmd([str(COSP), *args], cwd=cwd)


def test_version_and_help():
    require_tools(COSP, COSMIC)
    r = _cosp(["version"], None)
    assert r.returncode == 0 and r.stdout.startswith("cosp ")
    assert "(Sleipnir)" in r.stdout
    r = _cosp(["--help"], None)
    assert r.returncode == 0
    for word in ("new", "init", "add", "remove", "install", "index", "registry"):
        assert word in r.stdout
    r = run_cmd([str(COSMIC), "pkg", "--help"])
    assert r.returncode == 0 and "cosp" in r.stdout.lower()


def test_new_creates_project(tmp_path):
    require_tools(COSP)
    r = _cosp(["new", "nebula"], tmp_path)
    assert r.returncode == 0, r.stderr
    root = tmp_path / "nebula"
    assert (root / "cosp.toml").is_file()
    assert (root / "main.cos").is_file()
    assert (root / "README.md").is_file()
    text = (root / "cosp.toml").read_text(encoding="utf-8")
    assert 'name = "nebula"' in text and 'entry = "main.cos"' in text


def test_init_uses_name_option(tmp_path):
    require_tools(COSP)
    proj = tmp_path / "p"
    proj.mkdir()
    r = _cosp(["init", "--name", "myproj"], proj)
    assert r.returncode == 0, r.stderr
    assert (proj / "cosp.toml").is_file()
    assert 'name = "myproj"' in (proj / "cosp.toml").read_text(encoding="utf-8")


def _make_local_dep(tmp_path):
    root = tmp_path
    proj = root / "project"
    lib = root / "local_lib"
    proj.mkdir()
    lib.mkdir()
    (lib / "cosp.toml").write_text(
        '[package]\nname = "local_lib"\nversion = "1.2.3"\nentry = "lib.cos"\n', encoding="utf-8")
    (lib / "lib.cos").write_text("math_run 1 = ?\n", encoding="utf-8")
    (proj / "cosp.toml").write_text(
        '[package]\nname = "project"\nversion = "0.1.0"\nentry = "main.cos"\n\n'
        '[dependencies]\nlocal_lib = "../local_lib"\n', encoding="utf-8")
    (proj / "main.cos").write_text("print(1)\n", encoding="utf-8")
    return proj, lib


def test_local_dependency_install_and_lock(tmp_path):
    require_tools(COSP)
    proj, lib = _make_local_dep(tmp_path)
    r = _cosp(["install"], proj)
    assert r.returncode == 0, r.stderr
    lock = json.loads((proj / "cosp.lock").read_text(encoding="utf-8"))
    assert lock["lock_version"] == 1
    entry = lock["packages"]["local_lib"]
    assert entry["version"] == "1.2.3"
    assert entry["source"] == "../local_lib"
    assert len(entry["sha256"]) == 64 and all(c in "0123456789abcdef" for c in entry["sha256"])
    inst = proj / ".cosp" / "packages" / "local_lib" / "lib.cos"
    assert inst.is_file() and inst.read_text(encoding="utf-8") == "math_run 1 = ?\n"


def test_lock_mismatch_rejected_and_refresh(tmp_path):
    require_tools(COSP)
    proj, lib = _make_local_dep(tmp_path)
    assert _cosp(["install"], proj).returncode == 0
    inst = proj / ".cosp" / "packages" / "local_lib" / "lib.cos"
    original = inst.read_text(encoding="utf-8")
    (lib / "lib.cos").write_text("math_run 2 = ?\n", encoding="utf-8")
    r = _cosp(["install"], proj)
    assert r.returncode != 0
    assert "cosp.lock" in (r.stderr + r.stdout)
    assert inst.read_text(encoding="utf-8") == original  # failed install leaves the old copy


def test_remove_and_registry_listing(tmp_path):
    require_tools(COSP)
    proj, lib = _make_local_dep(tmp_path)
    assert _cosp(["install"], proj).returncode == 0
    r = _cosp(["remove", "local_lib"], proj)
    assert r.returncode == 0, r.stderr
    assert "local_lib" not in (proj / "cosp.toml").read_text(encoding="utf-8")
    r = _cosp(["registry", "list"], proj)
    assert r.returncode == 0, r.stderr


def test_build_and_run_project(tmp_path):
    require_tools(COSP, COSMIC)
    proj, _ = _make_local_dep(tmp_path)
    r = _cosp(["build"], proj)
    assert r.returncode == 0, r.stderr
    r = _cosp(["run"], proj)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "1"
