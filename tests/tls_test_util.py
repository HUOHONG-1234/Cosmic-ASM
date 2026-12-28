"""v22.3: local TLS 1.3 test server used by the HTTPS client tests."""

from __future__ import annotations

import datetime
import http.server
import socket
import ssl
import threading
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, rsa
from cryptography.x509.oid import NameOID

BODY = "hello over tls1.3"


def _key(kind: str):
    if kind == "rsa":
        return rsa.generate_private_key(public_exponent=65537, key_size=2048)
    return ec.generate_private_key(ec.SECP256R1())


def _name(cn: str) -> x509.Name:
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, cn)])


def make_ca(cn: str = "Cosmic Test Root CA", *, issuer_key=None, issuer_cert=None):
    """Creates a self-signed root CA, or an intermediate CA when an issuer is given."""
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(_name(cn))
        .issuer_name(issuer_cert.subject if issuer_cert is not None else _name(cn))
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=30))
        .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True, content_commitment=False, key_encipherment=False,
                data_encipherment=False, key_agreement=False, key_cert_sign=True,
                crl_sign=True, encipher_only=False, decipher_only=False),
            critical=True)
        .sign(issuer_key if issuer_key is not None else key, hashes.SHA256())
    )
    return key, cert
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(_name(cn))
        .issuer_name(_name(cn))
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=30))
        .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True, content_commitment=False, key_encipherment=False,
                data_encipherment=False, key_agreement=False, key_cert_sign=True,
                crl_sign=True, encipher_only=False, decipher_only=False),
            critical=True)
        .sign(key, hashes.SHA256())
    )
    return key, cert


def make_leaf(ca_key, ca_cert, *, cn: str = "localhost", kind: str = "ec",
              san: tuple[str, ...] = ("localhost",), days: int = 2,
              expired: bool = False):
    key = _key(kind)
    now = datetime.datetime.now(datetime.timezone.utc)
    if expired:
        nb, na = now - datetime.timedelta(days=10), now - datetime.timedelta(days=5)
    else:
        nb, na = now - datetime.timedelta(days=1), now + datetime.timedelta(days=days)
    names = [x509.DNSName(s) for s in san if not _is_ip(s)]
    names += [x509.IPAddress(__import__("ipaddress").ip_address(s)) for s in san if _is_ip(s)]
    builder = (
        x509.CertificateBuilder()
        .subject_name(_name(cn))
        .issuer_name(ca_cert.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(nb)
        .not_valid_after(na)
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(x509.SubjectAlternativeName(names), critical=False)
    )
    if kind == "rsa":
        builder = builder.add_extension(
            x509.KeyUsage(
                digital_signature=True, content_commitment=False, key_encipherment=True,
                data_encipherment=False, key_agreement=False, key_cert_sign=False,
                crl_sign=False, encipher_only=False, decipher_only=False),
            critical=True)
    cert = builder.sign(ca_key, hashes.SHA256())
    return key, cert


def _is_ip(s: str) -> bool:
    return all(ch.isdigit() or ch == "." for ch in s)


def _pem_cert(cert) -> bytes:
    return cert.public_bytes(serialization.Encoding.PEM)


def _pem_key(key) -> bytes:
    return key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption())


GZIP_BODY = "gzip body: " + BODY * 8
DEFLATE_BODY = "deflate body: " + BODY * 8


class _Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    connections = 0

    def setup(self):  # noqa: D401 - count accepted connections (keep-alive tests)
        type(self).connections += 1
        super().setup()

    def _reply(self, status, body=b"", headers=None):  # noqa: D401
        self.send_response(status)
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def _redirect(self, status, location):
        self.send_response(status)
        self.send_header("Location", location)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):  # noqa: N802
        body = BODY.encode()
        if self.path == "/chunked":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Content-Type", "text/plain")
            self.end_headers()
            for part in (b"abc", b"def"):
                self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
            self.wfile.write(b"0\r\n\r\n")
            return
        if self.path.startswith("/redir/"):
            n = int(self.path.rsplit("/", 1)[1])
            if n <= 0:
                self._reply(200, body)
            else:
                self._redirect(302, f"/redir/{n - 1}")
            return
        if self.path == "/redir-abs":
            port = self.server.server_address[1]
            self._redirect(301, f"https://localhost:{port}/")
            return
        if self.path == "/redir-loop":
            self._redirect(302, "/redir-loop")
            return
        if self.path == "/gzip":
            import gzip as _gzip
            self._reply(200, _gzip.compress(GZIP_BODY.encode()),
                        {"Content-Encoding": "gzip", "Content-Type": "text/plain"})
            return
        if self.path == "/deflate":
            import zlib as _zlib
            self._reply(200, _zlib.compress(DEFLATE_BODY.encode()),
                        {"Content-Encoding": "deflate", "Content-Type": "text/plain"})
            return
        if self.path == "/method":
            self._reply(200, self.command.encode())
            return
        if self.path == "/big.gz":
            import gzip as _gzip
            payload = (b"0123456789abcdef" * 4096)  # 64 KiB
            self._reply(200, _gzip.compress(payload), {"Content-Encoding": "gzip"})
            return
        self._reply(200, body, {"Content-Type": "text/plain", "X-Cosmic-Test": "yes"})

    def do_POST(self):  # noqa: N802
        n = int(self.headers.get("Content-Length", "0"))
        data = self.rfile.read(n)
        if self.path == "/redir303":
            self._redirect(303, "/method")
            return
        if self.path == "/redir307":
            self._redirect(307, "/echo")
            return
        self._reply(200, data)

    def log_message(self, *args):
        pass


class TlsServer:
    """A one-shot HTTPS server bound to 127.0.0.1 on an ephemeral port."""

    def __init__(self, cert, key, *, cert_chain=None, port: int = 0):
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", port), _Handler)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_3
        ctx.maximum_version = ssl.TLSVersion.TLSv1_3
        with tempfile_paths(cert, key, cert_chain) as (certfile, keyfile):
            ctx.load_cert_chain(certfile, keyfile)
        self.httpd.socket = ctx.wrap_socket(self.httpd.socket, server_side=True)
        self.port = self.httpd.server_address[1]
        self._thread = None

    def __enter__(self):
        self._thread = threading.Thread(target=self.httpd.serve_forever, kwargs={"poll_interval": 0.05},
                                        daemon=True)
        self._thread.start()
        return self

    def __exit__(self, *exc):
        self.httpd.shutdown()
        self.httpd.server_close()
        if self._thread:
            self._thread.join(timeout=5)

    @property
    def url(self) -> str:
        return f"https://localhost:{self.port}/"


class tempfile_paths:
    """Small context manager writing PEM files to a temporary directory."""

    def __init__(self, cert, key, cert_chain):
        self.cert = cert
        self.key = key
        self.chain = cert_chain
        self.dir = None

    def __enter__(self):
        import tempfile

        self.dir = tempfile.TemporaryDirectory()
        d = Path(self.dir.name)
        certfile = d / "cert.pem"
        keyfile = d / "key.pem"
        data = _pem_cert(self.cert)
        if self.chain:
            for c in self.chain:
                data += _pem_cert(c)
        certfile.write_bytes(data)
        keyfile.write_bytes(_pem_key(self.key))
        return str(certfile), str(keyfile)

    def __exit__(self, *exc):
        if self.dir:
            self.dir.cleanup()


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p
