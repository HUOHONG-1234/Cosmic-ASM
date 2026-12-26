"""v22.3: side-channel posture of the built-in TLS 1.3 client.

The handshake secrets never take a data-dependent branch: Finished/certificate
comparisons go through ``cosmic_ct_equal``, ephemeral secrets are wiped with
``cosmic_secure_zero``, and record authentication failures are fatal.  These
tests pin that structure down and check that the constant-time primitives the
client relies on behave correctly for the exotic inputs (length mismatch,
all-zero buffers).
"""

from __future__ import annotations

from pathlib import Path

from native_support import run_source, require_tools, COSMIC

ROOT = Path(__file__).resolve().parents[1]
TLS_SOURCES = [
    ROOT / "native" / "vm" / "tls13.c",
    ROOT / "native" / "vm" / "tls_x509.c",
    ROOT / "native" / "vm" / "tls_sig.c",
]

CT_SRC = """bytes A = [1, 2, 3, 4]
bytes B = [1, 2, 3, 4]
bytes C = [1, 2, 3, 5]
bytes D = [1, 2]
print(ct_equal_bytes(A, B))
print(ct_equal_bytes(A, C))
print(ct_equal_bytes(A, D))
print(ct_equal_text("secret", "secret"))
print(ct_equal_text("secret", "secreT"))
print(ct_select(1, 41, 42))
print(ct_select(0, 41, 42))
bytes Z = [9, 9, 9]
secure_zero(Z)
print(bytes_get(Z, 0))
"""


def test_tls_sources_use_constant_time_comparisons() -> None:
    for path in TLS_SOURCES:
        src = path.read_text(encoding="utf-8")
        # no secret material is ever compared with memcmp in the TLS client
        for line in src.splitlines():
            if "memcmp(" in line:
                assert any(k in line for k in ("issuer", "subject", "ts->der", "expect", "\\x60")), (
                    f"unexpected memcmp on secret material in {path.name}: {line.strip()}"
                )
    tls13 = (ROOT / "native" / "vm" / "tls13.c").read_text(encoding="utf-8")
    assert "cosmic_ct_equal(expect, body, 32)" in tls13, "Finished verify_data must use a constant-time compare"
    assert "cosmic_secure_zero(cpriv" in tls13, "the ephemeral x25519 key must be wiped"
    assert "cosmic_secure_zero(hs_secret" in tls13 and "cosmic_secure_zero(master" in tls13
    assert "cosmic_secure_zero(&h->c, sizeof(h->c))" in tls13, "per-connection keys must be wiped on close"
    # a failed record authentication must abort the connection instead of skipping the record
    assert "TLS record authentication failed" in tls13
    assert "return 0;" in tls13.split("TLS record authentication failed")[1][:200]

    sig = (ROOT / "native" / "vm" / "tls_sig.c").read_text(encoding="utf-8")
    assert "cosmic_ct_equal(em, expect, modlen) == 1" in sig, "RSA DigestInfo compare must be constant time"
    assert "cosmic_ct_equal(H, h2, hlen) != 1" in sig, "PSS hash compare must be constant time"


def test_constant_time_primitives_semantics(tmp_path: Path) -> None:
    require_tools(COSMIC)
    r = run_source(CT_SRC, opt=0, tmp_path=tmp_path, name="ct.cos", timeout=60)
    assert r.returncode == 0, r.stderr
    lines = [ln.strip() for ln in r.stdout.splitlines() if ln.strip()]
    assert lines == ["1", "0", "0", "1", "0", "41", "42", "0"]
