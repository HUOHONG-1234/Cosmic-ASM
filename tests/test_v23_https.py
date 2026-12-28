"""v23 (Reisen): HTTPS client extensions + new v23 APIs.

Covers redirects (301/302/303/307/308, absolute + loop), gzip/deflate content
decoding, keep-alive sessions, https_download, https_get/https_post, url_parse,
gzip_compress/gzip_decompress, file_sha256/file_sha512 and
matrix_det/matrix_inverse/matrix_norm.
"""

from __future__ import annotations

import hashlib
import hmac
import os
from pathlib import Path

import pytest

from native_support import run_source, run_cmd, require_tools, COSMIC, ROOT
from tls_test_util import BODY, DEFLATE_BODY, GZIP_BODY, TlsServer, _Handler, _pem_cert, make_ca, make_leaf

pytest.importorskip("cryptography")

PROG_GET = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function fetch(url : text)
{
    let r = https_get(url)
    print(r.ok)
    print(r.status)
    print(r.body)
    print(r.error)
    return 0
}
fetch("__URL__")
"""

PROG_HDR = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function fetch(url : text)
{
    let r = https_get(url)
    print("HDRS_BEGIN")
    print(r.headers)
    print("HDRS_END")
    print(r.body)
    print(r.error)
    return 0
}
fetch("__URL__")
"""

PROG_POST = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function post(url : text, body : text)
{
    let r = https_post(url, body)
    print(r.ok)
    print(r.status)
    print(r.body)
    return 0
}
post("__URL__", "__BODY__")
"""

PROG_SESSION = """record HttpResponse { ok, status, headers : text, body : text, error : text }
function run(url : text)
{
    let s = https_session_new()
    print(s > 0)
    let r1 = https_session_request(s, url)
    print(r1.ok)
    print(r1.status)
    print(r1.body)
    let r2 = https_session_request(s, url)
    print(r2.ok)
    print(r2.status)
    print(r2.body)
    https_session_free(s)
    return 0
}
run("__URL__")
"""

PROG_DOWNLOAD = """record HttpDownload { ok, status, bytes, error : text }
function run(url : text, path : text)
{
    let r = https_download(url, path)
    print(r.ok)
    print(r.status)
    print(r.bytes)
    print(r.error)
    return 0
}
run("__URL__", "__PATH__")
"""


def _run(tmp_path: Path, name: str, url: str, ca_pem: bytes, *, source_named: str = "PROG_GET",
         replace: dict | None = None):
    require_tools(COSMIC)
    ca_file = tmp_path / "ca.pem"
    ca_file.write_bytes(ca_pem)
    prog = globals()[source_named]
    for k, v in (replace or {}).items():
        prog = prog.replace(k, v)
    prog = prog.replace("__URL__", url)
    r = run_source(prog, opt=0, tmp_path=tmp_path, name=name, timeout=120,
                   env={"COSMIC_TLS_CAFILE": str(ca_file)})
    assert r.returncode == 0, r.stderr
    return r.stdout.splitlines()


@pytest.fixture()
def server():
    ca_key, ca_cert = make_ca()
    leaf_key, leaf_cert = make_leaf(ca_key, ca_cert)
    _Handler.connections = 0
    with TlsServer(leaf_cert, leaf_key) as srv:
        yield srv, _pem_cert(ca_cert)


def test_https_redirect_chain(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "redir.cos", srv.url + "redir/3", ca)
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == BODY


def test_https_redirect_absolute(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "redir_abs.cos", srv.url + "redir-abs", ca)
    assert lines[1].strip() == "200"
    assert lines[2].strip() == BODY


def test_https_redirect_loop_is_reported(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "redir_loop.cos", srv.url + "redir-loop", ca)
    assert lines[0].strip() == "0"
    assert lines[3].strip() != ""


def test_https_redirect_303_becomes_get(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "redir303.cos", srv.url + "redir303", ca,
                 source_named="PROG_POST", replace={"__BODY__": "payload"})
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == "GET"


def test_https_redirect_307_keeps_post(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "redir307.cos", srv.url + "redir307", ca,
                 source_named="PROG_POST", replace={"__BODY__": "keep-me"})
    assert lines[1].strip() == "200"
    assert lines[2].strip() == "keep-me"


def test_https_gzip_content_is_decoded(tmp_path: Path, server) -> None:
    srv, ca = server
    out = _run(tmp_path, "gzip.cos", srv.url + "gzip", ca, source_named="PROG_HDR")
    text = "\n".join(out)
    assert "Content-Encoding: gzip" in text
    body = text.split("HDRS_END", 1)[1].strip()
    assert body == GZIP_BODY


def test_https_deflate_content_is_decoded(tmp_path: Path, server) -> None:
    srv, ca = server
    out = _run(tmp_path, "deflate.cos", srv.url + "deflate", ca, source_named="PROG_HDR")
    text = "\n".join(out)
    assert "Content-Encoding: deflate" in text
    body = text.split("HDRS_END", 1)[1].strip()
    assert body == DEFLATE_BODY


def test_https_session_keepalive_reuses_connection(tmp_path: Path, server) -> None:
    srv, ca = server
    lines = _run(tmp_path, "session.cos", srv.url, ca, source_named="PROG_SESSION")
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "1" and lines[2].strip() == "200" and lines[3].strip() == BODY
    assert lines[4].strip() == "1" and lines[5].strip() == "200" and lines[6].strip() == BODY
    assert _Handler.connections == 1, "two requests in one session must share the TLS connection"


def test_https_download_to_file(tmp_path: Path, server) -> None:
    srv, ca = server
    out = tmp_path / "downloaded.bin"
    lines = _run(tmp_path, "download.cos", srv.url + "big.gz", ca,
                 source_named="PROG_DOWNLOAD", replace={"__PATH__": str(out).replace("\\", "/")})
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == str(65536)
    assert out.read_bytes() == b"0123456789abcdef" * 4096
    assert not (tmp_path / "downloaded.bin.part").exists()


def _run_aot(tmp_path: Path, name: str, url: str, ca_pem: bytes,
             *, source_named: str = "PROG_GET", replace: dict | None = None):
    """v23: build through the AOT image (cosmicrt) and run the native exe."""
    require_tools(COSMIC)
    ca_file = tmp_path / "ca.pem"
    ca_file.write_bytes(ca_pem)
    prog = globals()[source_named]
    for k, v in (replace or {}).items():
        prog = prog.replace(k, v)
    prog = prog.replace("__URL__", url)
    src = tmp_path / name
    src.write_text(prog, encoding="utf-8")
    exe = tmp_path / (Path(name).stem + (".exe" if os.name == "nt" else ""))
    r = run_cmd([str(COSMIC), "build", str(src), "--x64", "-O2", "-q", "-o", str(exe)],
                cwd=ROOT, timeout=180)
    assert r.returncode == 0, r.stderr
    r = run_cmd([str(exe)], env={"COSMIC_TLS_CAFILE": str(ca_file)}, timeout=120)
    assert r.returncode == 0, r.stderr
    return r.stdout.splitlines()


def test_https_aot_image_has_tls(tmp_path: Path, server) -> None:
    """v23: cosmicrt now carries the TLS stack, so AOT exes do real HTTPS
    (the v22.3 image returned a 'not available in this runtime image' stub)."""
    srv, ca = server
    lines = _run_aot(tmp_path, "aot_get.cos", srv.url, ca)
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == BODY
    assert lines[3].strip() == ""
    # redirect + gzip decoding + keep-alive also live in the image
    lines = _run_aot(tmp_path, "aot_gz.cos", srv.url + "redir/2", ca)
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == BODY
    out = tmp_path / "aot_downloaded.bin"
    lines = _run_aot(tmp_path, "aot_dl.cos", srv.url + "big.gz", ca,
                     source_named="PROG_DOWNLOAD", replace={"__PATH__": str(out).replace("\\", "/")})
    assert lines[0].strip() == "1"
    assert lines[1].strip() == "200"
    assert lines[2].strip() == str(65536)
    assert out.read_bytes() == b"0123456789abcdef" * 4096


V23_API_PROG = """record UrlInfo { ok, scheme, host, port, path, query }
function main()
{
    let text = "hello hello hello hello hello v23 v23 v23"
    let comp = gzip_compress(bytes_from_str(text))
    let back = gzip_decompress(comp)
    print(str_from_bytes(back))
    print(bytes_len(comp) < bytes_len(bytes_from_str(text)))
    print(bytes_len(gzip_decompress(bytes_from_str("garbage"))))
    let u = url_parse("https://example.com:8443/a/b?x=1&y=2")
    print(u.ok)
    print(u.scheme)
    print(u.host)
    print(u.port)
    print(u.path)
    print(u.query)
    let u2 = url_parse("https://plain.example/")
    print(u2.port)
    print(u2.path == "/")
    print(url_parse("nope").ok)
    print(file_sha256("__FILE__"))
    print(file_sha512("__FILE__"))
    print(file_sha256("__FILE__") != "")
    let m = matrix_identity(3)
    set m[0 * 3 + 0] = 4.0
    set m[1 * 3 + 1] = 2.0
    set m[2 * 3 + 2] = 0.5
    print(matrix_det(m))
    print(matrix_norm(m))
    print(matrix_norm(m, 1))
    print(matrix_norm(m, "inf"))
    print(matrix_norm(m, 2))
    let inv = matrix_inverse(m)
    print(inv[0])
    print(inv[4])
    let p = matrix_mul(m, inv)
    print(p[0])
    print(p[8])
    let t = matrix_identity(2)
    set t[0] = 1.0
    set t[1] = 2.0
    set t[2] = 3.0
    set t[3] = 4.0
    print(matrix_det(t))
    return 0
}
main()
"""


def test_v23_new_apis(tmp_path: Path) -> None:
    require_tools(COSMIC)
    data = b"cosmic v23 api test payload\n"
    f = tmp_path / "data.bin"
    f.write_bytes(data)
    src = V23_API_PROG.replace("__FILE__", str(f).replace("\\", "/"))
    r = run_source(src, opt=0, tmp_path=tmp_path, name="v23_apis.cos", timeout=120)
    assert r.returncode == 0, r.stderr
    out = [ln.strip() for ln in r.stdout.splitlines()]

    assert out[0] == "hello hello hello hello hello v23 v23 v23"
    assert out[1] == "1"
    assert out[2] == "0"
    assert out[3:9] == ["1", "https", "example.com", "8443", "/a/b", "x=1&y=2"]
    assert out[9] == "443"
    assert out[10] == "1"
    assert out[11] == "0"
    assert out[12] == hashlib.sha256(data).hexdigest()
    assert out[13] == hashlib.sha512(data).hexdigest()
    assert out[14] == "1"
    assert out[15] == "4"
    assert out[16] == "4.5"
    assert out[17] == "4"
    assert out[18] == "4"
    assert out[19] == "4"
    assert abs(float(out[20]) - 0.25) < 1e-9
    assert abs(float(out[21]) - 0.5) < 1e-9
    assert abs(float(out[22]) - 1.0) < 1e-9
    assert abs(float(out[23]) - 1.0) < 1e-9
    assert abs(float(out[24]) - (-2.0)) < 1e-9
