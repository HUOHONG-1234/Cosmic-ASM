"""v23.6 "Youmu" tests: OpenGL 1.1 wrapper (gl_* builtins, lib/gl.cos, offscreen rendering)."""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

import pytest

from native_support import COSMIC, ROOT, run_cmd, run_source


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


PIX_FN = """function px(x, y)
{
    let b = gl_read_pixels(x, y, 1, 1)
    return text_concat(text_concat(text_concat(to_text(bytes_get(b, 0)), ","), text_concat(to_text(bytes_get(b, 1)), ",")), to_text(bytes_get(b, 2)))
}
"""


def _triple(text: str) -> tuple[int, int, int]:
    r, g, b = (int(x) for x in text.strip().split(","))
    return r, g, b


def _close_to(got: tuple[int, int, int], want: tuple[int, int, int], tol: int = 2) -> bool:
    return all(abs(a - b) <= tol for a, b in zip(got, want))


@pytest.fixture(scope="module")
def gl_ok(tmp_path_factory):
    if os.name != "nt":
        pytest.skip("OpenGL is only available on Windows builds")
    tmp = tmp_path_factory.mktemp("glprobe")
    r = run_source("print(gl_available())\nprint(gl_open_offscreen(8, 8))\n", tmp_path=tmp, name="probe.cos")
    lines = r.stdout.strip().splitlines()
    if r.returncode != 0 or lines != ["1", "1"]:
        pytest.skip("no usable WGL offscreen context: " + (r.stderr or r.stdout))
    return True


def test_v236_gl_platform_availability(tmp_path: Path) -> None:
    r = run_source(
        "print(gl_available())\nprint(gl_is_open())\nprint(gl_is_window())\nprint(gl_should_close())\n"
        "print(gl_poll())\nprint(gl_width())\nprint(gl_height())\nprint(gl_get_error())\n",
        tmp_path=tmp_path, name="gl_state0.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.strip().splitlines()
    assert lines[1:] == ["0", "0", "0", "0", "0", "0", "0"]
    if os.name != "nt":
        assert lines[0] == "0"
        r2 = run_source(
            'print(gl_version() == "")\nprint(gl_renderer() == "")\nprint(gl_vendor() == "")\n'
            'print(gl_available())\nprint(gl_last_error())\n',
            tmp_path=tmp_path, name="gl_stub_text.cos")
        assert r2.returncode == 0, r2.stderr
        l2 = r2.stdout.strip().splitlines()
        assert l2[:4] == ["1", "1", "1", "0"]
        assert "OpenGL" in l2[4] and "not available" in l2[4]
        r3 = run_source("gl_open_offscreen(16, 16)\n", tmp_path=tmp_path, name="gl_stub_open.cos")
        assert r3.returncode != 0
        assert "OpenGL" in r3.stderr and "not available" in r3.stderr
    else:
        assert lines[0] == "1"


def test_v236_gl_offscreen_clear_and_read_pixels(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        "print(gl_open_offscreen(32, 32))\n"
        "print(gl_is_open())\n"
        "print(gl_is_window())\n"
        "print(gl_width())\n"
        "print(gl_height())\n"
        'print(gl_version() != "")\n'
        'print(gl_renderer() != "")\n'
        'print(gl_vendor() != "")\n'
        "gl_clear_color(1.0, 0.0, 0.0, 1.0)\n"
        "gl_clear()\n"
        "gl_finish()\n"
        "var p = gl_read_pixels(0, 0, 1, 1)\n"
        "print(bytes_len(p))\n"
        "print(bytes_get(p, 0))\nprint(bytes_get(p, 1))\nprint(bytes_get(p, 2))\nprint(bytes_get(p, 3))\n"
        "var q = gl_read_pixels(31, 31, 1, 1)\n"
        "print(bytes_get(q, 0))\n"
        "print(gl_get_error())\n"
        "print(gl_resize(40, 30))\n"
        "print(gl_width())\nprint(gl_height())\n"
        "print(gl_poll())\n"
        "gl_close()\n"
        "print(gl_is_open())\n",
        tmp_path=tmp_path, name="gl_clear.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.strip().splitlines()
    assert lines[0:5] == ["1", "1", "0", "32", "32"]
    assert lines[5:8] == ["1", "1", "1"]
    assert lines[8:14] == ["4", "255", "0", "0", "255", "255"]
    assert lines[14] == "0"
    assert lines[15:18] == ["1", "40", "30"]
    assert lines[18] == "1"
    assert lines[19] == "0"


def test_v236_gl_window_lifecycle(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        'print(gl_open("Cosmic GL test", 96, 64))\n'
        "print(gl_is_open())\n"
        "print(gl_is_window())\n"
        "print(gl_width())\nprint(gl_height())\n"
        'gl_set_title("renamed")\n'
        "gl_clear_color(0.0, 1.0, 0.0, 1.0)\n"
        "gl_clear()\n"
        "gl_swap()\n"
        "print(gl_poll())\n"
        "print(gl_should_close())\n"
        "gl_close()\n"
        "print(gl_is_open())\n",
        tmp_path=tmp_path, name="gl_window.cos")
    if r.returncode != 0:
        pytest.skip("cannot open a WGL window in this session: " + r.stderr)
    lines = r.stdout.strip().splitlines()
    assert lines[0:5] == ["1", "1", "1", "96", "64"]
    assert lines[5:8] == ["1", "0", "0"]


def test_v236_gl_triangle_rasterization(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        PIX_FN +
        "gl_open_offscreen(64, 64)\n"
        "gl_viewport(0, 0, 64, 64)\n"
        'gl_matrix_mode("projection")\n'
        "gl_load_identity()\n"
        "gl_ortho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0)\n"
        'gl_matrix_mode("modelview")\n'
        "gl_load_identity()\n"
        "gl_clear_color(0.0, 0.0, 1.0, 1.0)\n"
        "gl_clear()\n"
        "gl_color(1.0, 0.0, 0.0)\n"
        'gl_begin("triangles")\n'
        "gl_vertex(0.0, 0.0)\n"
        "gl_vertex(32.0, 0.0)\n"
        "gl_vertex(16.0, 64.0)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(8, 8))\n"
        "print(px(56, 32))\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_tri.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.strip().splitlines()
    assert lines == ["255,0,0", "0,0,255"], lines


def test_v236_gl_depth_test(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        PIX_FN +
        "gl_open_offscreen(32, 32)\n"
        "gl_viewport(0, 0, 32, 32)\n"
        "gl_clear_color(0.0, 0.0, 1.0, 1.0)\n"
        "gl_clear()\n"
        'gl_enable("depth_test")\n'
        'gl_depth_func("less")\n'
        "gl_depth_write(1)\n"
        # near red, then far green: depth test keeps the near red
        "gl_color(1.0, 0.0, 0.0)\n"
        'gl_begin("quads")\n'
        "gl_vertex3(-0.5, -0.5, -0.5)\n"
        "gl_vertex3(0.5, -0.5, -0.5)\n"
        "gl_vertex3(0.5, 0.5, -0.5)\n"
        "gl_vertex3(-0.5, 0.5, -0.5)\n"
        "gl_end()\n"
        "gl_color(0.0, 1.0, 0.0)\n"
        'gl_begin("quads")\n'
        "gl_vertex3(-0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, 0.5, 0.5)\n"
        "gl_vertex3(-0.5, 0.5, 0.5)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(16, 16))\n"
        # with depth testing off the far green overwrites
        'gl_disable("depth_test")\n'
        "gl_color(0.0, 1.0, 0.0)\n"
        'gl_begin("quads")\n'
        "gl_vertex3(-0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, 0.5, 0.5)\n"
        "gl_vertex3(-0.5, 0.5, 0.5)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(16, 16))\n"
        # draw order reversed: far green submitted first, near red second;
        # the depth buffer still lets the nearer red pass and overwrite it
        "gl_clear_color(0.0, 0.0, 1.0, 1.0)\n"
        "gl_clear()\n"
        "gl_depth_write(1)\n"
        'gl_enable("depth_test")\n'
        'gl_depth_func("less")\n'
        "gl_color(0.0, 1.0, 0.0)\n"
        'gl_begin("quads")\n'
        "gl_vertex3(-0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, -0.5, 0.5)\n"
        "gl_vertex3(0.5, 0.5, 0.5)\n"
        "gl_vertex3(-0.5, 0.5, 0.5)\n"
        "gl_end()\n"
        "gl_color(1.0, 0.0, 0.0)\n"
        'gl_begin("quads")\n'
        "gl_vertex3(-0.5, -0.5, -0.5)\n"
        "gl_vertex3(0.5, -0.5, -0.5)\n"
        "gl_vertex3(0.5, 0.5, -0.5)\n"
        "gl_vertex3(-0.5, 0.5, -0.5)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(16, 16))\n"
        "print(gl_get_error())\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_depth.cos")
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip().splitlines() == ["255,0,0", "0,255,0", "255,0,0", "0"]


def test_v236_gl_blend_and_cull_face(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        PIX_FN +
        "gl_open_offscreen(32, 32)\n"
        "gl_viewport(0, 0, 32, 32)\n"
        "gl_clear_color(0.0, 0.0, 1.0, 1.0)\n"
        "gl_clear()\n"
        'gl_enable("blend")\n'
        'gl_blend_func("src_alpha", "one_minus_src_alpha")\n'
        "gl_color4(1.0, 0.0, 0.0, 0.5)\n"
        'gl_begin("quads")\n'
        "gl_vertex(-1.0, -1.0)\n"
        "gl_vertex(1.0, -1.0)\n"
        "gl_vertex(1.0, 1.0)\n"
        "gl_vertex(-1.0, 1.0)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(16, 16))\n"
        'gl_disable("blend")\n'
        "gl_clear_color(0.2, 0.2, 0.2, 1.0)\n"
        "gl_clear()\n"
        'gl_enable("cull_face")\n'
        'gl_cull_face("back")\n'
        'gl_front_face("ccw")\n'
        "gl_color(1.0, 0.0, 0.0)\n"
        # counter-clockwise (front face): visible
        'gl_begin("triangles")\n'
        "gl_vertex(-0.8, -0.8)\n"
        "gl_vertex(0.8, -0.8)\n"
        "gl_vertex(0.0, 0.8)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(6, 6))\n"
        "gl_clear_color(0.2, 0.2, 0.2, 1.0)\n"
        "gl_clear()\n"
        # clockwise (back face): culled
        "gl_color(1.0, 0.0, 0.0)\n"
        'gl_begin("triangles")\n'
        "gl_vertex(-0.8, -0.8)\n"
        "gl_vertex(0.0, 0.8)\n"
        "gl_vertex(0.8, -0.8)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(6, 6))\n"
        'gl_cull_face("off")\n'
        "gl_color(0.0, 1.0, 0.0)\n"
        'gl_begin("triangles")\n'
        "gl_vertex(-0.8, -0.8)\n"
        "gl_vertex(0.0, 0.8)\n"
        "gl_vertex(0.8, -0.8)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(6, 6))\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_blend_cull.cos")
    assert r.returncode == 0, r.stderr
    lines = [_triple(x) for x in r.stdout.strip().splitlines()]
    assert _close_to(lines[0], (128, 0, 128)), lines
    assert lines[1] == (255, 0, 0), lines
    assert _close_to(lines[2], (51, 51, 51)), lines
    assert lines[3] == (0, 255, 0), lines


def test_v236_gl_texture_upload_and_sampling(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        PIX_FN +
        "gl_open_offscreen(32, 32)\n"
        "gl_viewport(0, 0, 32, 32)\n"
        "gl_clear_color(0.0, 0.0, 0.0, 1.0)\n"
        "gl_clear()\n"
        "var tex = gl_texture_create()\n"
        "print(tex > 0)\n"
        "gl_texture_bind(tex)\n"
        "gl_texture_upload(2, 2, [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255])\n"
        'gl_texture_param("min_filter", "nearest")\n'
        'gl_texture_param("mag_filter", "nearest")\n'
        'gl_texture_param("wrap_s", "clamp_to_edge")\n'
        'gl_texture_param("wrap_t", "clamp")\n'
        'gl_enable("texture_2d")\n'
        'gl_texture_env("replace")\n'
        "gl_color(1.0, 1.0, 1.0)\n"
        'gl_begin("quads")\n'
        "gl_tex_coord(0.0, 0.0)\n"
        "gl_vertex(-1.0, -1.0)\n"
        "gl_tex_coord(1.0, 0.0)\n"
        "gl_vertex(1.0, -1.0)\n"
        "gl_tex_coord(1.0, 1.0)\n"
        "gl_vertex(1.0, 1.0)\n"
        "gl_tex_coord(0.0, 1.0)\n"
        "gl_vertex(-1.0, 1.0)\n"
        "gl_end()\n"
        "gl_finish()\n"
        "print(px(4, 4))\n"
        "print(px(27, 4))\n"
        "print(px(27, 27))\n"
        "print(px(4, 27))\n"
        "print(gl_get_error())\n"
        "gl_texture_delete(tex)\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_tex.cos")
    assert r.returncode == 0, r.stderr
    raw = r.stdout.strip().splitlines()
    assert raw[0] == "1"
    lines = [_triple(x) for x in raw[1:5]]
    assert lines[0] == (255, 0, 0)
    assert lines[1] == (0, 255, 0)
    assert lines[2] == (255, 255, 0)
    assert lines[3] == (0, 0, 255)
    assert raw[5] == "0"


def test_v236_gl_texture_upload_bad_length_fails(gl_ok, tmp_path: Path) -> None:
    r = run_source(
        "gl_open_offscreen(16, 16)\n"
        "var tex = gl_texture_create()\n"
        "gl_texture_bind(tex)\n"
        "gl_texture_upload(2, 2, [1, 2, 3])\n",
        tmp_path=tmp_path, name="gl_tex_bad.cos")
    assert r.returncode != 0
    assert "gl_texture_upload" in r.stderr and "16" in r.stderr


def test_v236_gl_screenshot_png(gl_ok, tmp_path: Path) -> None:
    shutil.copy2(ROOT / "lib" / "gl.cos", tmp_path / "gl.cos")
    shot = tmp_path / "gl_shot.png"
    src = f"""#%include = "gl.cos"
print(gl_open_offscreen(64, 48))
gl_setup_2d(64, 48)
gl_clear_color(0.0, 0.0, 1.0, 1.0)
gl_clear()
gl_color(1.0, 0.0, 0.0)
gl_rect(0.0, 0.0, 32.0, 24.0)
gl_finish()
var all = gl_read_pixels(0, 0, 64, 48)
print(bytes_len(all))
print(gl_screenshot("{shot.as_posix()}"))
print(gl_last_error() == "")
gl_close()
"""
    r = run_source(src, tmp_path=tmp_path, name="gl_shot.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.strip().splitlines()
    assert lines == ["1", str(64 * 48 * 4), "1", "1"], lines
    data = shot.read_bytes()
    w, h, _ = _decode_png_rgba(data)
    assert (w, h) == (64, 48)
    # gl_setup_2d draws with a top-left origin; the PNG is flipped so row 0 is
    # the top of the screen: the red rect covers the top-left quarter.
    assert _pixel(data, 8, 8) == (255, 0, 0, 255)
    assert _pixel(data, 50, 8) == (0, 0, 255, 255)
    assert _pixel(data, 8, 40) == (0, 0, 255, 255)
    assert _pixel(data, 50, 40) == (0, 0, 255, 255)


def test_v236_gl_lib_helpers_2d(gl_ok, tmp_path: Path) -> None:
    shutil.copy2(ROOT / "lib" / "gl.cos", tmp_path / "gl.cos")
    r = run_source(
        PIX_FN +
        '#%include = "gl.cos"\n'
        "gl_open_offscreen(96, 96)\n"
        "gl_setup_2d(96, 96)\n"
        "gl_clear_color(0.0, 0.0, 0.0, 1.0)\n"
        "gl_clear()\n"
        "gl_color_hex(0xFF0000)\n"
        "gl_rect(0.0, 0.0, 96.0, 96.0)\n"
        "gl_color(0.0, 1.0, 0.0)\n"
        "gl_triangle(0.0, 0.0, 96.0, 0.0, 48.0, 96.0)\n"
        "gl_rgb(0, 0, 255)\n"
        "gl_rect(60.0, 60.0, 36.0, 36.0)\n"
        "gl_rgba(255, 255, 0, 255)\n"
        "gl_line(0.0, 90.0, 40.0, 90.0)\n"
        "gl_finish()\n"
        # screen pixel (sx, sy) with sy from the top; read_pixels y is bottom-up
        "print(px(48, 48))\n"      # triangle body (green)
        "print(px(2, 2))\n"        # bottom-left (read y is bottom-up): red background, outside triangle
        "print(px(80, 15))\n"      # bottom-right: blue rect
        "print(gl_get_error())\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_lib2d.cos")
    assert r.returncode == 0, r.stderr
    lines = r.stdout.strip().splitlines()
    assert lines[0] == "0,255,0", lines
    assert lines[1] == "255,0,0", lines
    assert lines[2] == "0,0,255", lines
    assert lines[3] == "0"


def test_v236_gl_lib_helpers_3d(gl_ok, tmp_path: Path) -> None:
    shutil.copy2(ROOT / "lib" / "gl.cos", tmp_path / "gl.cos")
    r = run_source(
        PIX_FN +
        '#%include = "gl.cos"\n'
        "gl_open_offscreen(96, 96)\n"
        "gl_setup_3d(60.0, 1.0, 0.5, 50.0)\n"
        "gl_look_at(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0)\n"
        "gl_clear_color(0.0, 0.0, 0.0, 1.0)\n"
        "gl_clear()\n"
        "gl_color(1.0, 0.5, 0.0)\n"
        "gl_cube_solid(2.0)\n"
        "gl_finish()\n"
        "print(px(48, 48))\n"      # front face of the cube at the screen centre
        "print(px(2, 2))\n"        # outside the cube: background
        "print(gl_get_error())\n"
        # wireframe helpers must not raise and must leave GL error-free
        "gl_clear()\n"
        "gl_color(0.0, 1.0, 1.0)\n"
        "gl_cube(2.0)\n"
        "gl_grid(4, 1.0)\n"
        "gl_line_width(2.0)\n"
        "gl_point_size(2.0)\n"
        "gl_finish()\n"
        "print(gl_get_error())\n"
        "gl_close()\n",
        tmp_path=tmp_path, name="gl_lib3d.cos")
    assert r.returncode == 0, r.stderr
    lines = [_triple(x) if "," in x else (int(x),) for x in r.stdout.strip().splitlines()]
    assert _close_to(lines[0], (255, 128, 0), tol=3), lines
    assert lines[1] == (0, 0, 0), lines
    assert lines[2] == (0,)
    assert lines[3] == (0,)


def test_v236_gl_errors_without_context(gl_ok, tmp_path: Path) -> None:
    for call in ('gl_begin("triangles")', "gl_clear()", "gl_read_pixels(0, 0, 1, 1)",
                 'gl_enable("depth_test")', "gl_swap()", 'gl_screenshot("x.png")'):
        r = run_source(call + "\n", tmp_path=tmp_path, name="gl_noctx.cos")
        assert r.returncode != 0, call
        assert "OpenGL" in r.stderr, (call, r.stderr)
    r = run_source('gl_open_offscreen(16, 16)\ngl_begin("bogus_mode")\n',
                   tmp_path=tmp_path, name="gl_badname.cos")
    assert r.returncode != 0
    assert "bogus_mode" in r.stderr and "OpenGL" in r.stderr
    r = run_source("gl_open_offscreen(0, 16)\n", tmp_path=tmp_path, name="gl_badsize.cos")
    assert r.returncode != 0
    assert "gl_open_offscreen" in r.stderr


def test_v236_gl_aot_offscreen_parity(gl_ok, tmp_path: Path) -> None:
    shutil.copy2(ROOT / "lib" / "gl.cos", tmp_path / "gl.cos")
    src_text = (
        PIX_FN +
        '#%include = "gl.cos"\n'
        "gl_open_offscreen(32, 32)\n"
        "gl_setup_2d(32, 32)\n"
        "gl_clear_color(0.0, 0.0, 1.0, 1.0)\n"
        "gl_clear()\n"
        "gl_color(1.0, 1.0, 0.0)\n"
        "gl_rect(8.0, 8.0, 16.0, 16.0)\n"
        "gl_finish()\n"
        "print(px(12, 20))\n"
        "print(px(2, 2))\n"
        "gl_close()\n"
    )
    src = tmp_path / "gl_aot.cos"
    src.write_text(src_text, encoding="utf-8")
    interp = run_cmd([str(COSMIC), "run", "--no-cache", str(src)])
    assert interp.returncode == 0, interp.stderr
    exe = tmp_path / ("gl_aot.exe" if os.name == "nt" else "gl_aot")
    built = run_cmd([str(COSMIC), "build", str(src), "--x64", "-O2", "-q", "-o", str(exe)])
    assert built.returncode == 0, built.stderr
    native = run_cmd([str(exe)])
    assert native.returncode == 0, native.stderr
    assert native.stdout == interp.stdout
    assert interp.stdout.strip().splitlines() == ["255,255,0", "0,0,255"]
