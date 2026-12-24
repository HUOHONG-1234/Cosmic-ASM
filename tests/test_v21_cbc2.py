"""v21 tests: CBC2 bytecode format, verifier, CBC1 ESU legacy and convert CLI."""

from __future__ import annotations

import os
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "native" / "build"
COSMIC = BUILD / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
COSMICC = BUILD / ("cosmicc.exe" if sys.platform == "win32" else "cosmicc")
FIXTURES = ROOT / "tests" / "fixtures" / "cbc1"

CBC2_MAGIC = b"CBC2"
CBC2_HEADER_SIZE = 96
CBC_FLAG_STRICT = 0x0001
CBC_FLAG_TOLERANT = 0x0008
CBC2_FEAT_PYINT = 1
CBC2_FEAT_TOLERANT = 2
CBC2_FEAT_TYPES = 4


def run(cmd, cwd=ROOT, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=cwd, env=env)


def write_src(tmp_path: Path, text: str, name: str = "prog.cos") -> Path:
    src = tmp_path / name
    src.write_text(text, encoding="utf-8")
    return src


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def hdr_u16(b: bytes, off: int) -> int:
    return struct.unpack_from("<H", b, off)[0]


def hdr_u32(b: bytes, off: int) -> int:
    return struct.unpack_from("<I", b, off)[0]


def crc_ok(b: bytes) -> bool:
    stored = hdr_u32(b, 60)
    copy = bytearray(b)
    copy[60:64] = b"\0\0\0\0"
    return (zlib.crc32(copy) & 0xFFFFFFFF) == stored


def fix_crc(b: bytearray) -> None:
    b[60:64] = b"\0\0\0\0"
    struct.pack_into("<I", b, 60, zlib.crc32(b) & 0xFFFFFFFF)


def compile_cbc(tmp_path: Path, src: Path, *args: str) -> bytes:
    out = tmp_path / "out.cbc"
    r = run([COSMICC, src, "-o", out, *args])
    assert r.returncode == 0, err_text(r)
    return out.read_bytes()


def test_cbc2_header_sections_and_crc(tmp_path):
    src = write_src(tmp_path, "#%math = int\n#%tolerant = on\nfunction f()\n{\n    return 2 ** 100\n}\nprint(f())\n")
    bc = compile_cbc(tmp_path, src, "-O2")
    assert bc[:4] == CBC2_MAGIC
    assert hdr_u16(bc, 4) == 2
    flags = hdr_u16(bc, 6)
    assert flags & CBC_FLAG_TOLERANT
    assert hdr_u16(bc, 70) == CBC2_HEADER_SIZE
    assert hdr_u16(bc, 72) == 2
    assert hdr_u32(bc, 64) == 96
    assert hdr_u16(bc, 68) == 4
    assert hdr_u32(bc, 76) == (CBC2_FEAT_PYINT | CBC2_FEAT_TOLERANT | CBC2_FEAT_TYPES)
    assert hdr_u32(bc, 48) == 160
    assert crc_ok(bc)
    # Sections: CONST, FUNC, LINE, CODE, canonical back-to-back layout.
    ids = []
    prev_end = 160
    for i in range(4):
        sid, off, size, sflags = struct.unpack_from("<IIII", bc, 96 + i * 16)
        ids.append(sid)
        assert sflags == 0
        assert off == prev_end
        prev_end = off + size
    assert ids == [1, 2, 3, 4]
    # v22: TYP1 blob is appended after CODE and referenced by header 80/84.
    types_off = hdr_u32(bc, 80)
    types_size = hdr_u32(bc, 84)
    assert types_off == prev_end
    assert types_size >= 20
    assert types_off + types_size == len(bc)
    assert bc[types_off:types_off + 4] == b"TYP1"
    assert hdr_u32(bc, 88) == 0 and hdr_u32(bc, 92) == 0
    assert hdr_u32(bc, 52) == struct.unpack_from("<IIII", bc, 96 + 3 * 16)[1]
    assert hdr_u32(bc, 24) == struct.unpack_from("<IIII", bc, 96 + 3 * 16)[2]

    dump = run([COSMIC, "dump", tmp_path / "out.cbc"])
    assert dump.returncode == 0, err_text(dump)
    assert out_text(dump).splitlines()[0].startswith("CBC2")


def test_cbc2_verifier_rejects_malformed(tmp_path):
    src = write_src(tmp_path, "function f()\n{\n    return 1 + 2\n}\nprint(f())\n")
    good = compile_cbc(tmp_path, src)
    assert crc_ok(good)

    def rejected(mutate, needle):
        bad = bytearray(good)
        mutate(bad)
        p = tmp_path / "bad.cbc"
        p.write_bytes(bad)
        r = run([COSMIC, "run", p, "--no-jit"])
        assert r.returncode == 1, (bytes(bad[:16]), out_text(r), err_text(r))
        assert needle in err_text(r), err_text(r)

    rejected(lambda b: b.__setitem__(len(b) - 1, b[len(b) - 1] ^ 0xFF), "checksum")
    rejected(lambda b: b.__setitem__(0, ord("X")), "bytecode")
    rejected(lambda b: (b.__setitem__(4, 9), fix_crc(b)), "version")
    rejected(lambda b: (b.__setitem__(70, 64), b.__setitem__(71, 0), fix_crc(b)), "header_size")
    rejected(lambda b: (b.__setitem__(6, 0x80), fix_crc(b)), "reserved flag")
    rejected(lambda b: (b.__setitem__(6, CBC_FLAG_STRICT | CBC_FLAG_TOLERANT), fix_crc(b)), "strict and tolerant")
    rejected(lambda b: (b.__setitem__(13, 99), fix_crc(b)), "invalid math_mode")
    rejected(lambda b: (struct.pack_into("<I", b, 76, CBC2_FEAT_PYINT), fix_crc(b)), "required_features")
    rejected(lambda b: (struct.pack_into("<I", b, 48, len(b) + 16), fix_crc(b)), "const")
    rejected(lambda b: (struct.pack_into("<I", b, 52, len(b) - 1), fix_crc(b)), "code")


def test_cbc1_legacy_load_warning_and_suppression(tmp_path):
    simple = FIXTURES / "simple.cbc"
    r = run([COSMIC, "run", simple, "--no-jit"])
    assert r.returncode == 0, err_text(r)
    assert out_text(r).strip() == "3"
    assert "warning: CBC1 bytecode is in ESU legacy mode; rebuild as CBC2" in err_text(r)

    r2 = run([COSMIC, "run", simple, "--no-jit", "--no-warnings"])
    assert r2.returncode == 0, err_text(r2)
    assert out_text(r2).strip() == "3"
    assert err_text(r2) == ""

    env = dict(os.environ, COSMIC_NO_DEPRECATION="1")
    r3 = run([COSMIC, "run", simple, "--no-jit"], env=env)
    assert r3.returncode == 0, err_text(r3)
    assert err_text(r3) == ""

    for name, want in (("loops.cbc", "128"), ("tryfunc.cbc", "10")):
        rn = run([COSMIC, "run", FIXTURES / name, "--no-jit"])
        assert rn.returncode == 0, err_text(rn)
        assert out_text(rn).strip() == want
        assert "ESU legacy" in err_text(rn)

    dump = run([COSMIC, "dump", simple])
    assert dump.returncode == 0, err_text(dump)
    assert "CBC1 (ESU legacy)" in out_text(dump)

    build = run([COSMIC, "build", simple, "-o", tmp_path / "reject.cbc"])
    assert build.returncode == 1
    assert "CBC1" in err_text(build) and "convert" in err_text(build)


def test_cbc1_convert_and_cbc2_copy(tmp_path):
    simple = FIXTURES / "simple.cbc"
    out = tmp_path / "simple_cbc2.cbc"
    r = run([COSMIC, "convert", simple, "-o", out, "-q"])
    assert r.returncode == 0, err_text(r)
    bc = out.read_bytes()
    assert bc[:4] == CBC2_MAGIC and hdr_u16(bc, 4) == 2
    assert hdr_u16(bc, 70) == CBC2_HEADER_SIZE
    assert hdr_u16(bc, 68) == 4
    assert crc_ok(bc)
    rr = run([COSMIC, "run", out, "--no-jit"])
    assert rr.returncode == 0, err_text(rr)
    assert out_text(rr).strip() == "3"
    assert "warning:" not in err_text(rr)

    copy = tmp_path / "copy.cbc"
    r2 = run([COSMIC, "convert", out, "-o", copy, "-q"])
    assert r2.returncode == 0, err_text(r2)
    assert copy.read_bytes() == bc

    bad = tmp_path / "bad.cbc"
    bad.write_bytes(b"CBC2" + b"\0" * 32)
    r3 = run([COSMIC, "convert", bad, "-o", tmp_path / "x.cbc"])
    assert r3.returncode == 1

    for name, want in (("loops.cbc", "128"), ("tryfunc.cbc", "10")):
        o = tmp_path / (name + ".conv.cbc")
        rc = run([COSMIC, "convert", FIXTURES / name, "-o", o, "-q"])
        assert rc.returncode == 0, err_text(rc)
        rr2 = run([COSMIC, "run", o, "--no-jit"])
        assert rr2.returncode == 0, err_text(rr2)
        assert out_text(rr2).strip() == want


def test_cbc1_build_with_x64_warns_and_runs(tmp_path):
    exe = tmp_path / ("legacy.exe" if sys.platform == "win32" else "legacy")
    r = run([COSMIC, "build", FIXTURES / "simple.cbc", "--x64", "-q", "-o", exe])
    assert r.returncode == 0, err_text(r)
    assert "CBC1 bytecode is in ESU legacy mode" in err_text(r)
    rr = subprocess.run([str(exe)], capture_output=True, cwd=ROOT)
    assert rr.returncode == 0
    assert out_text(rr).strip() == "3"


def test_tolerant_cli_flags_written_to_cbc2_header(tmp_path):
    src = write_src(tmp_path, "function f()\n{\n    return 1\n}\nprint(f())\n")
    out = tmp_path / "tol.cbc"
    r = run([COSMIC, "build", src, "-o", out, "--tolerant", "-q"])
    assert r.returncode == 0, err_text(r)
    bc = out.read_bytes()
    assert hdr_u16(bc, 6) & CBC_FLAG_TOLERANT
    assert hdr_u32(bc, 76) & CBC2_FEAT_TOLERANT
    assert crc_ok(bc)

    out2 = tmp_path / "tolc.cbc"
    r2 = run([COSMICC, "--tolerant", src, "-O2", "-o", out2])
    assert r2.returncode == 0, err_text(r2)
    assert out2.read_bytes() == bc

    chk = run([COSMIC, "check", src, "--tolerant"])
    assert chk.returncode == 0, err_text(chk)
