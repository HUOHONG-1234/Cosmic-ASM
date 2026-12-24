"""v22 tests: CBC2 TYPES (TYP1) format emission, validation and tooling."""

from __future__ import annotations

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

CBC2_FEAT_TYPES = 4
TYP1_MAGIC = 0x31505954


def run(cmd, env=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, cwd=ROOT, env=env)


def err_text(r) -> str:
    return r.stderr.decode("utf-8", "replace")


def out_text(r) -> str:
    return r.stdout.decode("utf-8", "replace")


def hdr_u32(b: bytes, off: int) -> int:
    return struct.unpack_from("<I", b, off)[0]


def fix_crc(b: bytearray) -> None:
    struct.pack_into("<I", b, 60, 0)
    struct.pack_into("<I", b, 60, zlib.crc32(bytes(b)) & 0xFFFFFFFF)


def compile_src(tmp_path: Path, src_text: str, *args: str) -> bytes:
    src = tmp_path / "prog.cos"
    out = tmp_path / "prog.cbc"
    src.write_text(src_text, encoding="utf-8")
    r = run([COSMICC, src, "-o", out, *args])
    assert r.returncode == 0, err_text(r)
    return out.read_bytes()


SRC = """#%math = float64
function leaf(x, y)
{
    return x * 2.0 + y
}
function loop(n)
{
    let s = 0.0
    let i = 0
    while (i < n)
    {
        set s = s + (i * 0.5)
        set i = i + 1
    }
    return s
}
var alpha = 1.0
print(leaf(alpha, 2.0) + loop(4))
"""


def test_types_layout_all_opt_levels(tmp_path):
    blobs = []
    for lvl in ("-O0", "-O1", "-O2", "-O3"):
        bc = compile_src(tmp_path, SRC, lvl)
        assert bc[:4] == b"CBC2"
        feat = hdr_u32(bc, 76)
        assert feat & CBC2_FEAT_TYPES
        assert hdr_u32(bc, 88) == 0 and hdr_u32(bc, 92) == 0
        types_off = hdr_u32(bc, 80)
        types_size = hdr_u32(bc, 84)
        code_off = hdr_u32(bc, 52)
        code_count = hdr_u32(bc, 24)
        assert types_off == code_off + code_count
        assert types_size >= 20
        assert types_off + types_size == len(bc)
        assert bc[types_off:types_off + 4] == b"TYP1"
        assert struct.unpack_from("<I", bc, types_off)[0] == TYP1_MAGIC
        assert struct.unpack_from("<H", bc, types_off + 4)[0] == 1
        assert struct.unpack_from("<H", bc, types_off + 6)[0] == 0
        nfuncs = struct.unpack_from("<I", bc, types_off + 8)[0]
        assert nfuncs > 0
        blobs.append((lvl, bc))
    # Same source/level is deterministic.
    assert compile_src(tmp_path, SRC, "-O2") == compile_src(tmp_path, SRC, "-O2")
    # dump --types prints summary and header says types=yes.
    r = run([COSMIC, "dump", tmp_path / "prog.cbc", "--types"])
    assert r.returncode == 0, err_text(r)
    txt = out_text(r)
    assert "types=yes" in txt.splitlines()[0]
    assert "TYPES version=1" in txt
    assert "global " in txt


def test_convert_cbc1_has_no_types(tmp_path):
    out = tmp_path / "conv.cbc"
    r = run([COSMIC, "convert", FIXTURES / "simple.cbc", "-o", out, "-q"])
    assert r.returncode == 0, err_text(r)
    bc = out.read_bytes()
    assert not (hdr_u32(bc, 76) & CBC2_FEAT_TYPES)
    assert hdr_u32(bc, 80) == 0 and hdr_u32(bc, 84) == 0
    assert hdr_u32(bc, 88) == 0 and hdr_u32(bc, 92) == 0
    rr = run([COSMIC, "run", out, "--no-jit"])
    assert rr.returncode == 0, err_text(rr)
    assert out_text(rr).strip() == "3"


def test_malformed_types_rejected(tmp_path):
    good = bytearray(compile_src(tmp_path, SRC, "-O2"))
    off = hdr_u32(good, 80)

    def rejected(mutate, needle):
        bad = bytearray(good)
        mutate(bad)
        fix_crc(bad)
        p = tmp_path / "bad.cbc"
        p.write_bytes(bad)
        r = run([COSMIC, "run", p, "--no-jit"])
        assert r.returncode == 1, (out_text(r), err_text(r))
        assert needle in err_text(r), err_text(r)

    rejected(lambda b: b.__setitem__(off, b[off] ^ 0xFF), "corrupt CBC2 types:")
    rejected(lambda b: struct.pack_into("<I", b, off + 12, hdr_u32(bytes(b), off + 12) + 1),
             "corrupt CBC2 types:")
    rejected(lambda b: struct.pack_into("<I", b, 84, hdr_u32(bytes(b), 84) - 4), "types")
    rejected(lambda b: struct.pack_into("<I", b, 76, hdr_u32(bytes(b), 76) & ~CBC2_FEAT_TYPES), "types")
    # Corrupt first local type byte to an out-of-range value.
    first_local = off + 20 + 32
    rejected(lambda b: b.__setitem__(first_local, 0xFE), "corrupt CBC2 types:")


def test_header_only_crc_change_rejected(tmp_path):
    bc = bytearray(compile_src(tmp_path, SRC, "-O2"))
    off = hdr_u32(bc, 80)
    # Change a byte inside TYPES without fixing CRC.
    bc[off + 4] ^= 0xFF
    p = tmp_path / "badcrc.cbc"
    p.write_bytes(bc)
    r = run([COSMIC, "run", p, "--no-jit"])
    assert r.returncode == 1
    assert "checksum" in err_text(r)
