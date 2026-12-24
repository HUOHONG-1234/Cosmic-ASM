from __future__ import annotations

import os
import struct
import zlib
from pathlib import Path

import pytest

from native_support import ROOT, run_source


def _decode_png_rgba(data: bytes) -> tuple[int, int, bytes]:
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    width = height = 0
    color_type = 0
    idat = bytearray()
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        kind = data[pos + 4:pos + 8]
        payload = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            width, height, depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", payload)
            assert depth == 8 and interlace == 0
        elif kind == b"IDAT":
            idat += payload
        elif kind == b"IEND":
            break
    channels = {2: 3, 6: 4}[color_type]
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    fixed = bytearray()
    prev = bytearray(stride)
    off = 0
    for _ in range(height):
        filt = raw[off]
        off += 1
        row = bytearray(raw[off:off + stride])
        off += stride
        for i in range(stride):
            a = row[i - channels] if i >= channels else 0
            b = prev[i]
            c = prev[i - channels] if i >= channels else 0
            if filt == 1:
                row[i] = (row[i] + a) & 255
            elif filt == 2:
                row[i] = (row[i] + b) & 255
            elif filt == 3:
                row[i] = (row[i] + ((a + b) >> 1)) & 255
            elif filt == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 255
        fixed += row
        prev = row
    if channels == 3:
        rgba = bytearray()
        for i in range(0, len(fixed), 3):
            rgba += fixed[i:i + 3] + b"\xff"
        return width, height, bytes(rgba)
    return width, height, bytes(fixed)


def _pixel(data: bytes, x: int, y: int) -> tuple[int, int, int, int]:
    w, h, rgba = _decode_png_rgba(data)
    assert 0 <= x < w and 0 <= y < h
    i = (y * w + x) * 4
    return rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]


@pytest.mark.skipif(os.name != "nt", reason="Direct2D is Windows-only")
def test_d2d_offscreen_drawing_and_screenshot(tmp_path: Path) -> None:
    shot = tmp_path / "shot.png"
    src = f"""print(d2d_rgb(1, 2, 3))
print(d2d_rgba(1, 2, 3, 128))
print(d2d_open_offscreen(160, 100))
d2d_clear(d2d_rgb(10, 20, 30))
d2d_fill_rect(10, 10, 40, 30, d2d_rgb(255, 0, 0))
d2d_draw_rect(60, 10, 30, 30, d2d_rgb(0, 255, 0), 4)
d2d_fill_round_rect(100, 10, 40, 30, 8, d2d_rgb(0, 0, 255))
d2d_fill_rect_gradient(10, 55, 50, 20, d2d_rgb(255, 0, 0), d2d_rgb(0, 0, 255), 0)
d2d_fill_circle(130, 70, 14, d2d_rgb(255, 255, 0))
d2d_line(0, 99, 159, 99, d2d_rgb(255, 255, 255), 1)
d2d_push_clip(0, 0, 160, 50)
d2d_fill_rect(0, 0, 5, 5, d2d_rgb(0, 255, 255))
d2d_pop_clip()
print(d2d_text_width("Hello 世界", 18) > 10)
print(d2d_text_width("Hello 世界", 18) > d2d_text_width("Hi", 18))
print(d2d_text_height("one two three four five six seven eight", 80, 16) > 10)
d2d_text("Hello 世界", 10, 70, 18, d2d_rgb(255, 255, 255))
d2d_text_wrapped("wrapped text line", 70, 60, 80, 18, 14, d2d_rgb(255, 255, 255))
print(d2d_present())
print(d2d_frame_count())
print(d2d_screenshot("{shot.as_posix()}"))
print(d2d_last_error() == "")
print(d2d_is_open())
d2d_close()
print(d2d_is_open())
"""
    r = run_source(src, tmp_path=tmp_path, name="d2d_draw.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == str(0xFF010203)
    assert lines[1] == str((128 << 24) | (1 << 16) | (2 << 8) | 3)
    assert lines[2] == "1"
    assert lines[3:6] == ["1", "1", "1"]
    assert lines[6:10] == ["1", "1", "1", "1"]
    assert lines[10:12] == ["1", "0"]
    assert shot.is_file()
    data = shot.read_bytes()
    w, h, _ = _decode_png_rgba(data)
    assert (w, h) == (160, 100)
    assert _pixel(data, 20, 20) == (255, 0, 0, 255)
    assert _pixel(data, 0, 99 - 20) == (10, 20, 30, 255)
    assert _pixel(data, 61, 20) == (0, 255, 0, 255)


@pytest.mark.skipif(os.name != "nt", reason="Direct2D is Windows-only")
def test_d2d_image_load_bytes_and_region(tmp_path: Path) -> None:
    first = tmp_path / "first.png"
    second = tmp_path / "second.png"
    src = f"""print(d2d_open_offscreen(64, 64))
d2d_clear(d2d_rgb(255, 0, 0))
print(d2d_screenshot("{first.as_posix()}"))
d2d_close()
var data = read_bytes("{first.as_posix()}")
var img = d2d_image_load_bytes(data)
print(img > 0)
print(d2d_image_width(img))
print(d2d_image_height(img))
print(d2d_open_offscreen(64, 64))
d2d_clear(d2d_rgb(0, 0, 0))
d2d_draw_image(img, 0, 0, 32, 32, 255)
d2d_draw_image_region(img, 0, 0, 16, 16, 32, 32, 32, 32, 128)
print(d2d_present())
print(d2d_screenshot("{second.as_posix()}"))
d2d_image_free(img)
print(d2d_image_width(img))
print(d2d_image_load("missing_image_xyz.png"))
print(strlen(d2d_last_error()) > 0)
d2d_close()
"""
    r = run_source(src, tmp_path=tmp_path, name="d2d_img.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "1"
    assert lines[1] == "1"
    assert lines[2] == "1"
    assert lines[3] == "64" and lines[4] == "64"
    assert lines[5] == "1"
    assert lines[6] == "1"
    assert lines[7] == "1"
    assert lines[8] == "0"
    assert lines[9] == "0"
    assert lines[10] == "1"
    data = second.read_bytes()
    assert _pixel(data, 10, 10) == (255, 0, 0, 255)
    assert _pixel(data, 40, 40) == (128, 0, 0, 255)


@pytest.mark.skipif(os.name != "nt", reason="Direct2D is Windows-only")
def test_galgame_headless_choose_and_render(tmp_path: Path) -> None:
    (tmp_path / "lib").mkdir()
    (tmp_path / "lib" / "galgame.cos").write_bytes((ROOT / "lib" / "galgame.cos").read_bytes())
    shot = tmp_path / "preview.png"
    src = f"""#%include = "lib/galgame.cos"
gal_init_offscreen(320, 200)
gal_textbox_style(10, 120, 300, 70, 0xE6101426, 0xFF8C7BD8, 0xFFFFFFFF, 0xFFFFD166, 16)
print(gal_choose("alpha\\nbeta\\ngamma"))
print(gal_choose(""))
print(gal_choose("solo"))
gal_say("Clang", "你好，Cosmic!")
gal_render()
print(gal_screenshot("{shot.as_posix()}"))
gal_shutdown()
print("ok")
"""
    r = run_source(src, tmp_path=tmp_path, name="galgame_preview.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout.splitlines() == ["0", "-1", "0", "1", "ok"]
    assert shot.is_file()
    w, h, _ = _decode_png_rgba(shot.read_bytes())
    assert (w, h) == (320, 200)


def test_audio_failure_is_non_fatal(tmp_path: Path) -> None:
    src = """print(audio_bgm("no_such_audio_file.wav"))
print(strlen(audio_last_error()) > 0)
print(audio_se("no_such_audio_file.wav"))
audio_stop_all()
print(audio_master_volume(55))
"""
    r = run_source(src, tmp_path=tmp_path, name="audio.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "0"
    assert lines[1] == "1"
    assert lines[2] == "0"
    if os.name == "nt":
        assert lines[3] == "55"
