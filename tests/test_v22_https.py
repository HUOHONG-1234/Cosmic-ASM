"""v22.3: the built-in HTTPS client (`https_request`) does a real TLS 1.3
handshake and verifies the certificate chain, the validity window and the host
name against the trust store (here: a PEM bundle named by COSMIC_TLS_CAFILE).
"""

from __future__ import annotations

import os
import socket
import threading
from pathlib import Path

import pytest

from native_support import run_source, require_tools, COSMIC
from tls_test_util import BODY, TlsServer, _pem_cert, make_ca, make_leaf

pytest.importorskip("cryptography")

PROG = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function fetch(url : text)
{
    let r = https_request(url)
    print(r.ok)
    print(r.status)
    print(r.headers)
    print(r.body)
    print(r.error)
    return r.status
}
fetch("__URL__")
"""

PROG_POST = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function post(url : text, payload : text)
{
    let r = https_request(url, "POST", "Content-Type: text/plain\\r\\n", payload)
    print(r.ok)
    print(r.status)
    print(r.body)
    return r.status
}
post("__URL__", "ping-pong")
"""


def _run(tmp_path: Path, name: str, url: str, ca_pem: bytes | None, *, source: str | None = None):
    require_tools(COSMIC)
    env = {}
    if ca_pem is not None:
        ca_file = tmp_path / "ca.pem"
        ca_file.write_bytes(ca_pem)
        env["COSMIC_TLS_CAFILE"] = str(ca_file)
    src = source if source is not None else PROG.replace("__URL__", url)
    r = run_source(src, opt=0, tmp_path=tmp_path, name=name, timeout=120, env=env)
    assert r.returncode == 0, r.stderr
    return [ln for ln in r.stdout.splitlines()]


def test_https_get_success(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "get.cos", srv.url, _pem_cert(ca_cert))
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert "X-Cosmic-Test: yes" in "\n".join(lines[2:-2])
    assert lines[-2].strip() == BODY
    assert lines[-1].strip() == ""


def test_https_chunked_response(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "chunked.cos", srv.url + "chunked", _pem_cert(ca_cert))
    assert lines[1].strip() == "200"
    assert lines[-2].strip() == "abcdef"


def test_https_post_echo(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "post.cos", srv.url, _pem_cert(ca_cert),
                     source=PROG_POST.replace("__URL__", srv.url))
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == "ping-pong"


def test_https_rsa_leaf_certificate(tmp_path: Path) -> None:
    """An RSA leaf exercises rsa_pss_rsae_sha256 CertificateVerify + PKCS#1 cert sigs."""
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert, kind="rsa")
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "rsa.cos", srv.url, _pem_cert(ca_cert))
    assert lines[0].strip() == "1"
    assert lines[-2].strip() == BODY


def test_https_intermediate_chain(tmp_path: Path) -> None:
    root_key, root_cert = make_ca("Cosmic Root")
    int_key, int_cert = make_ca("Cosmic Intermediate", issuer_key=root_key, issuer_cert=root_cert)
    leaf_key, leaf_cert = make_leaf(int_key, int_cert)
    with TlsServer(leaf_cert, leaf_key, cert_chain=[int_cert]) as srv:
        lines = _run(tmp_path, "chain.cos", srv.url, _pem_cert(root_cert))
    assert lines[0].strip() == "1"
    assert lines[-2].strip() == BODY


def test_https_missing_intermediate_is_rejected(tmp_path: Path) -> None:
    root_key, root_cert = make_ca("Cosmic Root")
    int_key, int_cert = make_ca("Cosmic Intermediate", issuer_key=root_key, issuer_cert=root_cert)
    leaf_key, leaf_cert = make_leaf(int_key, int_cert)
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "nochain.cos", srv.url, _pem_cert(root_cert))
    assert lines[0].strip() == "0"
    assert "trusted root" in lines[-1]


def test_https_untrusted_ca_is_rejected(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    other_key, other_cert = make_ca("Someone Else")
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "untrusted.cos", srv.url, _pem_cert(other_cert))
    assert lines[0].strip() == "0"
    assert lines[1].strip() == "0"
    assert "trusted root" in lines[-1]


def test_https_hostname_mismatch_is_rejected(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert, cn="example.com", san=("example.com",))
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "host.cos", srv.url, _pem_cert(ca_cert))
    assert lines[0].strip() == "0"
    assert "does not match host" in lines[-1]


def test_https_expired_certificate_is_rejected(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert, expired=True)
    with TlsServer(leaf_cert, leaf_key) as srv:
        lines = _run(tmp_path, "expired.cos", srv.url, _pem_cert(ca_cert))
    assert lines[0].strip() == "0"
    assert "not valid at the current time" in lines[-1]


def test_https_rejects_tampered_record(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    with TlsServer(leaf_cert, leaf_key) as srv:
        with TamperProxy(srv.port) as proxy:
            lines = _run(tmp_path, "tamper.cos", f"https://localhost:{proxy.port}/", _pem_cert(ca_cert))
    assert lines[0].strip() == "0"
    assert "authentication failed" in lines[-1]


def test_https_requires_https_scheme(tmp_path: Path) -> None:
    lines = _run(tmp_path, "scheme.cos", "http://localhost:1/", None)
    assert lines[0].strip() == "0"
    assert "must start with 'https://'" in lines[-1]


def test_https_connection_refused_reports_error(tmp_path: Path) -> None:
    ca_key, ca_cert = make_ca()
    port = _free_port()
    lines = _run(tmp_path, "refused.cos", f"https://localhost:{port}/", _pem_cert(ca_cert))
    assert lines[0].strip() == "0"
    assert lines[-1].strip() != ""


def _free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class TamperProxy:
    """TCP relay that corrupts one byte of the first encrypted server record
    (content type 0x17) so that record authentication must fail."""

    def __init__(self, target_port: int):
        self.target_port = target_port
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self._sockets: list[socket.socket] = []
        threading.Thread(target=self._serve, daemon=True).start()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        for s in self._sockets + [self.listener]:
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                s.close()
            except OSError:
                pass

    def _serve(self):
        try:
            cli, _ = self.listener.accept()
        except OSError:
            return
        up = socket.create_connection(("127.0.0.1", self.target_port))
        self._sockets += [cli, up]
        threading.Thread(target=self._pump_client, args=(cli, up), daemon=True).start()
        pending = b""
        flipped = False
        try:
            while True:
                data = up.recv(65536)
                if not data:
                    break
                pending += data
                out = b""
                while len(pending) >= 5:
                    rtype = pending[0]
                    rlen = int.from_bytes(pending[3:5], "big")
                    if len(pending) < 5 + rlen:
                        break
                    rec = bytearray(pending[:5 + rlen])
                    pending = pending[5 + rlen:]
                    if rtype == 0x17 and not flipped:
                        rec[5] ^= 0x01
                        flipped = True
                    out += bytes(rec)
                if out:
                    cli.sendall(out)
        except OSError:
            pass
        finally:
            for s in (cli, up):
                try:
                    s.close()
                except OSError:
                    pass

    @staticmethod
    def _pump_client(cli, up):
        try:
            while True:
                data = cli.recv(65536)
                if not data:
                    break
                up.sendall(data)
        except OSError:
            pass