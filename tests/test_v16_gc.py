from __future__ import annotations

import os
import shutil
import struct
import zlib
from pathlib import Path

from native_support import ROOT, run_source


def _gal_source(body: str, tmp_path: Path) -> str:
    copy = tmp_path / "galgame.cos"
    if not copy.exists():
        shutil.copyfile(ROOT / "lib" / "galgame.cos", copy)
    return '#%include = "galgame.cos"\n' + body


def _small_png(path: Path, rgba: tuple[int, int, int, int], w: int = 8, h: int = 8) -> None:
    raw = bytearray()
    row = bytes(rgba) * w
    for _ in range(h):
        raw += b"\x00" + row

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)

    data = b"\x89PNG\r\n\x1a\n"
    data += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(raw)))
    data += chunk(b"IEND", b"")
    path.write_bytes(data)


def test_gc_lazy_pins_and_strict(tmp_path: Path) -> None:
    src = """print(gc_is_lazy())
print(gc_lazy(1))
print(gc_is_lazy())
gc_pin({a})
gc_pin({a})
gc_pin({b})
print(gc_pinned_count())
gc_unpin({a})
print(gc_pinned_count())
gc_unpin({a})
gc_unpin({b})
print(gc_pinned_count())
The_world(stop)
The_world(force)
The_world(start)
gc_collect()
print(gc_lazy(0))
print(gc_is_lazy())
"""
    r = run_source(src, tmp_path=tmp_path, name="gc.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "0\n1\n1\n3\n2\n0\n0\n0\n"


def test_strict_allows_gc_lazy_and_forbids_gc_pin(tmp_path: Path) -> None:
    src = "#%strict = on\nprint(gc_lazy(1))\nprint(gc_is_lazy())\ngc_collect()\n"
    r = run_source(src, tmp_path=tmp_path, name="gc_strict.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "1\n1\n"
    bad = "#%strict = on\ngc_pin({x})\n"
    r = run_source(bad, tmp_path=tmp_path, name="gc_bad.cos")
    assert r.returncode != 0
    assert "gc_pin is forbidden" in r.stderr


def test_galgame_import_enables_lazy_gc_only_on_demand(tmp_path: Path) -> None:
    plain = run_source("print(gc_is_lazy())\n", tmp_path=tmp_path, name="plain.cos")
    assert plain.returncode == 0
    assert plain.stdout.strip() == "0"
    src = _gal_source("print(gc_is_lazy())\nprint(gal_init_offscreen(64, 48))\nprint(gc_is_lazy())\nprint(gal_shutdown())\n", tmp_path)
    r = run_source(src, tmp_path=tmp_path, name="imported.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "1\n1\n1\n1\n"


def test_galgame_module_logic_and_save(tmp_path: Path) -> None:
    src = _gal_source(
        """print(gal_init_offscreen(320, 240))
print(gal_text_speed(60))
print(gal_auto_mode(1))
print(gal_bg_color(0xFF203040))
gal_say("Narrator", "Hello GalGame 世界")
print(gal_save(3, "route=1;line=5"))
print(gal_save_exists(3))
print(gal_load(3))
print(gal_delete_save(3))
print(gal_save_exists(3))
print(gal_shutdown())
""",
        tmp_path,
    )
    # run in tmp_path so saves/ stays inside the test directory
    # (run_source uses repo root cwd, so clean-up is handled via slot 3 delete)
    r = run_source(src, tmp_path=tmp_path, name="gal_logic.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "1\n60\n1\n1\n1\n1\nroute=1;line=5\n1\n0\n1\n"
    saves = ROOT / "saves"
    if saves.is_dir() and not any(saves.iterdir()):
        saves.rmdir()


def test_galgame_strict_include(tmp_path: Path) -> None:
    src = "#%strict = on\n" + _gal_source(
        "print(gc_is_lazy())\nprint(gal_init_offscreen(64, 48))\nprint(gal_shutdown())\n",
        tmp_path,
    )
    r = run_source(src, tmp_path=tmp_path, name="gal_strict.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout == "1\n1\n1\n"


def test_galgame_resource_survives_force_and_drop(tmp_path: Path) -> None:
    if os.name != "nt":
        return
    bg = tmp_path / "bg.png"
    shot = tmp_path / "gal_shot.png"
    _small_png(bg, (255, 0, 0, 255))
    src = _gal_source(
        f"""print(gal_init_offscreen(64, 48))
print(gal_bg("{bg.as_posix()}"))
var dropped = d2d_image_load("{bg.as_posix()}")
The_world(force)
print(gal_bg_transition("{bg.as_posix()}", 0))
The_world(force)
gal_update()
print(gal_screenshot("{shot.as_posix()}"))
print(gal_shutdown())
print(d2d_is_open())
""",
        tmp_path,
    )
    r = run_source(src, tmp_path=tmp_path, name="gal_retain.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "1"
    assert lines[1] == "1"
    assert lines[2] == "1"
    assert lines[3] == "1"
    assert lines[4] == "1"
    assert lines[5] == "0"
    assert shot.is_file()
    from test_v16_d2d import _pixel

    assert _pixel(shot.read_bytes(), 10, 10) == (255, 0, 0, 255)
