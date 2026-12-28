"""v23 (Reisen): PCLMULQDQ CRC-32 folding vs Python zlib.crc32 and the table path."""

from __future__ import annotations

import os
import random
import subprocess
import zlib
from pathlib import Path

from native_support import COSMIC, ROOT

PROG = """print(crc32(read_bytes("__PATH__")))
print(crc32(bytes_from_str("123456789")))
"""


def _crc(tmp_path: Path, blob: bytes, extra_env: dict | None = None) -> str:
    data = tmp_path / f"d{len(blob)}_{len(list(tmp_path.iterdir()))}.bin"
    data.write_bytes(blob)
    src = tmp_path / f"c{data.stem}.cos"
    src.write_text(PROG.replace("__PATH__", str(data).replace("\\", "/")), encoding="utf-8")
    env = dict(os.environ)
    env.pop("COSMIC_NO_PCLMUL", None)
    if extra_env:
        env.update(extra_env)
    r = subprocess.run([str(COSMIC), "run", str(src), "--no-cache"],
                       capture_output=True, cwd=ROOT, env=env)
    assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return r.stdout.decode().strip().replace("\r\n", "\n")


def test_crc32_pclmul_matches_zlib(tmp_path):
    rng = random.Random(1234)
    lengths = [0, 1, 7, 63, 64, 65, 127, 128, 129, 191, 192, 255, 256, 257,
               1000, 4095, 4096, 4097, 65537]
    for n in lengths:
        blob = bytes(rng.getrandbits(8) for _ in range(n)) if n <= 4096 else os.urandom(n)
        want = zlib.crc32(blob) & 0xFFFFFFFF
        got = _crc(tmp_path, blob)
        lines = got.splitlines()
        assert int(lines[0]) == want, (n, lines[0], want)
        assert int(lines[1]) == 3421780262, lines[1]


def test_crc32_table_fallback_matches_pclmul(tmp_path):
    rng = random.Random(99)
    for n in (64, 65, 127, 128, 1000, 65536):
        blob = os.urandom(n) if n >= 1000 else bytes(rng.getrandbits(8) for _ in range(n))
        want = zlib.crc32(blob) & 0xFFFFFFFF
        fast = _crc(tmp_path, blob)
        slow = _crc(tmp_path, blob, {"COSMIC_NO_PCLMUL": "1"})
        assert fast == slow, (n, fast, slow)
        assert int(slow.splitlines()[0]) == want, (n, want)
