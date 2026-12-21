"""v15: build Debian (.deb) and Arch (.pkg.tar.zst) packages for Linux x86_64.

Usage (on Linux, or through WSL2 Ubuntu from Windows)::

    python3 scripts/package_linux.py --native-dir native/build --out prebuilt/v15
    python3 scripts/package_linux.py --native-dir native/build --out dist --formats deb
    python3 scripts/package_linux.py --native-dir native/build --out dist --formats arch

The packages install:
  * /usr/bin/{cosmic,cosmicc,cosmicvm,cosp}
  * libcosmic_core.so and libcosmic_vm.so* under the distro library directory
  * /usr/include/cosmic/{vm.h,runtime.h,ide.h}
  * LICENSE, README-syntax.md and RELEASE_NOTES.md

On Debian, ``--glibc-min`` defaults to the build host's glibc version (Ubuntu
22.04 builds with 2.35, which is compatible with Debian 12's 2.36+ and Arch).
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
from dataclasses import dataclass
from pathlib import Path

_SCRIPT_DIR = Path(__file__).resolve().parent
if str(_SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(_SCRIPT_DIR))

from package_release import _REPO_ROOT, _read_version, _sha256  # noqa: E402

_FIXED_MTIME = 0
_PACKAGE_NAME = "cosmic-asm"
_MAINTAINER = "Cosmic ASM Maintainers <HUOHONG-1234@users.noreply.github.com>"
_HOMEPAGE = "https://github.com/HUOHONG-1234/Cosmic-ASM"
_DESCRIPTION = "Cosmic ASM native toolchain (compiler, VM/JIT, package manager, CosmicSession SDK)"
_TOOLS = ("cosmic", "cosmicc", "cosmicvm", "cosp")
_HEADERS = ("vm.h", "runtime.h", "ide.h")
_DOCS = ("README-syntax.md", "RELEASE_NOTES.md", "LICENSE")


@dataclass
class Entry:
    path: str  # relative to package root, e.g. "usr/bin/cosmic"
    data: bytes | None = None
    mode: int = 0o644
    linkname: str | None = None


def _parse_glibc_version(text: str) -> tuple[int, int]:
    m = re.match(r"^\s*(\d+)\.(\d+)", text or "")
    if not m:
        raise SystemExit(f"package_linux: invalid glibc version {text!r}")
    return int(m.group(1)), int(m.group(2))


def _detect_glibc() -> str:
    name, ver = platform.libc_ver()
    if name.lower() != "glibc" or not ver:
        return ""
    return ver


def _norm_glibc_min(override: str | None) -> str:
    if override:
        major, minor = _parse_glibc_version(override)
        return f"{major}.{minor}"
    detected = _detect_glibc()
    if not detected:
        raise SystemExit("package_linux: cannot detect glibc; pass --glibc-min (e.g. 2.35 for Debian 12)")
    major, minor = _parse_glibc_version(detected)
    return f"{major}.{minor}"


def _collect_entries(native_dir: Path) -> list[Entry]:
    entries: list[Entry] = []
    missing = [name for name in _TOOLS if not (native_dir / name).is_file()]
    if missing:
        raise SystemExit(f"package_linux: missing build outputs: {', '.join(missing)}")
    for name in _TOOLS:
        entries.append(Entry(f"usr/bin/{name}", (native_dir / name).read_bytes(), 0o755))

    core = native_dir / "libcosmic_core.so"
    if not core.is_file():
        raise SystemExit(f"package_linux: missing {core} (build cosmic_core first)")
    entries.append(Entry("usr/@LIBDIR@/libcosmic_core.so", core.read_bytes(), 0o755))

    vm_so = native_dir / "libcosmic_vm.so"
    vm_soname = native_dir / "libcosmic_vm.so.1"
    if vm_soname.is_file():
        entries.append(Entry("usr/@LIBDIR@/libcosmic_vm.so.1", vm_soname.read_bytes(), 0o755))
        entries.append(Entry("usr/@LIBDIR@/libcosmic_vm.so", mode=0o777, linkname="libcosmic_vm.so.1"))
    elif vm_so.is_file():
        entries.append(Entry("usr/@LIBDIR@/libcosmic_vm.so", vm_so.read_bytes(), 0o755))

    for header in _HEADERS:
        src = _REPO_ROOT / "native" / "include" / "cosmic" / header
        if src.is_file():
            entries.append(Entry(f"usr/include/cosmic/{header}", src.read_bytes(), 0o644))
    for doc in _DOCS:
        src = _REPO_ROOT / doc
        if src.is_file():
            entries.append(Entry(f"__DOC__/{doc}", src.read_bytes(), 0o644))
    return entries


def _materialize(entries: list[Entry], libdir: str, docdir: str) -> list[Entry]:
    out: list[Entry] = []
    for e in entries:
        path = e.path.replace("@LIBDIR@", libdir)
        if path.startswith("__DOC__/"):
            name = path[len("__DOC__/"):]
            if name == "LICENSE":
                # Keep LICENSE at the distro license path; the Debian copyright
                # file also carries the MIT text.
                out.append(Entry("__LICENSE__", e.data, 0o644))
                continue
            path = f"{docdir}/{name}"
        out.append(Entry(path, e.data, e.mode, e.linkname))
    return out


def _tar_info(name: str, mode: int, size: int = 0, is_symlink: bool = False) -> tarfile.TarInfo:
    info = tarfile.TarInfo(name)
    info.size = 0 if is_symlink else size
    info.mode = mode
    info.mtime = _FIXED_MTIME
    info.uid = 0
    info.gid = 0
    info.uname = "root"
    info.gname = "root"
    if is_symlink:
        info.type = tarfile.SYMTYPE
    return info


def _write_tar_gz(entries: list[Entry], prefix: str = "", extra: list[Entry] | None = None) -> bytes:
    all_entries = list(entries)
    if extra:
        all_entries.extend(extra)
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.GNU_FORMAT) as tf:
            _add_entries_to_tar(tf, all_entries, prefix)
    return buf.getvalue()


def _add_entries_to_tar(tf: tarfile.TarFile, entries: list[Entry], prefix: str) -> None:
    dirs: set[str] = set()
    for e in entries:
        parts = e.path.split("/")[:-1]
        acc = ""
        for part in parts:
            acc = f"{acc}/{part}" if acc else part
            dirs.add(acc)
    for d in sorted(dirs):
        arc = f"{prefix}{d}/"
        info = _tar_info(arc, 0o755)
        info.type = tarfile.DIRTYPE
        tf.addfile(info)
    for e in sorted(entries, key=lambda x: x.path):
        arc = f"{prefix}{e.path}"
        if e.linkname is not None:
            info = _tar_info(arc, e.mode, is_symlink=True)
            info.linkname = e.linkname
            tf.addfile(info)
        else:
            data = e.data if e.data is not None else b""
            info = _tar_info(arc, e.mode, len(data))
            tf.addfile(info, io.BytesIO(data))


def _write_ar(path: Path, members: list[tuple[str, bytes]]) -> None:
    with path.open("wb") as f:
        f.write(b"!<arch>\n")
        for name, data in members:
            if len(name) > 15:
                raise SystemExit(f"package_linux: ar member name too long: {name}")
            header = (
                f"{name + '/':<16}"
                f"{0:<12}{0:<6}{0:<6}{'100644':<8}"
                f"{len(data):<10}`\n"
            ).encode("ascii")
            if len(header) != 60:
                raise SystemExit(f"package_linux: internal ar header error for {name}")
            f.write(header)
            f.write(data)
            if len(data) % 2:
                f.write(b"\n")


def _md5sums(entries: list[Entry]) -> bytes:
    lines = []
    for e in sorted(entries, key=lambda x: x.path):
        if e.linkname is not None or e.data is None:
            continue
        lines.append(f"{hashlib.md5(e.data).hexdigest()}  {e.path}\n")
    return "".join(lines).encode("utf-8")


def _control_text(version: str, pkgrel: str, glibc_min: str, installed_size: int) -> str:
    return (
        f"Package: {_PACKAGE_NAME}\n"
        f"Version: {version}-{pkgrel}\n"
        "Section: devel\n"
        "Priority: optional\n"
        "Architecture: amd64\n"
        f"Maintainer: {_MAINTAINER}\n"
        f"Depends: libc6 (>= {glibc_min})\n"
        "Recommends: curl\n"
        f"Installed-Size: {installed_size}\n"
        f"Homepage: {_HOMEPAGE}\n"
        f"Description: {_DESCRIPTION}\n"
        " Cosmic ASM is a self-hosted compiler/VM/JIT toolchain with an embeddable\n"
        " C VM and the v15 full-stack CosmicSession host ABI.\n"
    )


def build_deb(native_dir: Path, out_dir: Path, version: str, pkgrel: str, glibc_min: str) -> Path:
    base = _collect_entries(native_dir)
    entries = _materialize(base, "lib/x86_64-linux-gnu", f"usr/share/doc/{_PACKAGE_NAME}")
    license_entry = next((e for e in entries if e.path == "__LICENSE__"), None)
    entries = [e for e in entries if e.path != "__LICENSE__"]
    if license_entry is not None:
        entries.append(Entry(f"usr/share/doc/{_PACKAGE_NAME}/copyright", license_entry.data, 0o644))
    installed_size = sum(len(e.data) for e in entries if e.data is not None)
    control = _control_text(version, pkgrel, glibc_min, (installed_size + 1023) // 1024)
    control_entries = [
        Entry("control", control.encode("utf-8"), 0o644),
        Entry("md5sums", _md5sums(entries), 0o644),
    ]
    control_tar = _write_tar_gz(control_entries, prefix="./")
    data_tar = _write_tar_gz(entries, prefix="./")
    out_path = out_dir / f"{_PACKAGE_NAME}_{version}-{pkgrel}_amd64.deb"
    _write_ar(out_path, [
        ("debian-binary", b"2.0\n"),
        ("control.tar.gz", control_tar),
        ("data.tar.gz", data_tar),
    ])
    return out_path


def _pkginfo(version: str, pkgrel: str, installed_size: int) -> str:
    return (
        f"pkgname = {_PACKAGE_NAME}\n"
        f"pkgbase = {_PACKAGE_NAME}\n"
        f"pkgver = {version}-{pkgrel}\n"
        f"pkgdesc = {_DESCRIPTION}\n"
        f"url = {_HOMEPAGE}\n"
        f"builddate = 1767225600\n"
        f"packager = {_MAINTAINER}\n"
        f"size = {installed_size}\n"
        "arch = x86_64\n"
        "license = MIT\n"
        "depend = glibc\n"
    )


def _tar_bytes_uncompressed(entries: list[Entry]) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
        _add_entries_to_tar(tf, entries, prefix="")
    return buf.getvalue()


def _compress_zstd(data: bytes) -> bytes:
    try:
        import zstandard  # type: ignore
        return zstandard.ZstdCompressor(level=19, write_content_size=True).compress(data)
    except ImportError:
        pass
    zstd = shutil.which("zstd")
    if not zstd:
        raise SystemExit("package_linux: building .pkg.tar.zst needs Python zstandard or the zstd CLI")
    proc = subprocess.run([zstd, "-q", "-19", "-c"], input=data, capture_output=True, timeout=120)
    if proc.returncode != 0:
        raise SystemExit(f"package_linux: zstd failed: {proc.stderr.decode('utf-8', 'replace')}")
    return proc.stdout


def build_arch(native_dir: Path, out_dir: Path, version: str, pkgrel: str) -> Path:
    base = _collect_entries(native_dir)
    entries = _materialize(base, "lib", f"usr/share/doc/{_PACKAGE_NAME}")
    license_entry = next((e for e in entries if e.path == "__LICENSE__"), None)
    entries = [e for e in entries if e.path != "__LICENSE__"]
    if license_entry is not None:
        entries.append(Entry(f"usr/share/licenses/{_PACKAGE_NAME}/LICENSE", license_entry.data, 0o644))
    installed_size = sum(len(e.data) for e in entries if e.data is not None)
    entries.append(Entry(".PKGINFO", _pkginfo(version, pkgrel, installed_size).encode("utf-8"), 0o644))
    out_path = out_dir / f"{_PACKAGE_NAME}-{version}-{pkgrel}-x86_64.pkg.tar.zst"
    out_path.write_bytes(_compress_zstd(_tar_bytes_uncompressed(entries)))
    return out_path


def _update_sums(out_dir: Path, produced: list[Path]) -> None:
    sums_path = out_dir / "SHA256SUMS.txt"
    existing: dict[str, str] = {}
    if sums_path.is_file():
        for line in sums_path.read_text(encoding="utf-8").splitlines():
            parts = line.split()
            if len(parts) == 2:
                existing[parts[1]] = parts[0]
    for path in produced:
        existing[path.name] = _sha256(path)
    sums_path.write_text("".join(f"{existing[name]}  {name}\n" for name in sorted(existing)), encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="build Cosmic ASM Debian/Arch Linux packages")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--out", default=str(_REPO_ROOT / "dist"))
    parser.add_argument("--formats", choices=["all", "deb", "arch"], default="all")
    parser.add_argument("--version", default=None)
    parser.add_argument("--pkgrel", default="1")
    parser.add_argument("--glibc-min", default=None)
    args = parser.parse_args(argv)

    if sys.platform != "linux":
        raise SystemExit("package_linux: must run on Linux (use WSL2 Ubuntu on Windows)")

    native_dir = Path(args.native_dir).resolve()
    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    detected_version, codename = _read_version(native_dir, "linux-x64")
    version = args.version or detected_version
    glibc_min = _norm_glibc_min(args.glibc_min)

    produced: list[Path] = []
    if args.formats in ("all", "deb"):
        produced.append(build_deb(native_dir, out_dir, version, args.pkgrel, glibc_min))
    if args.formats in ("all", "arch"):
        produced.append(build_arch(native_dir, out_dir, version, args.pkgrel))
    _update_sums(out_dir, produced)

    print(f"cosmic {version} ({codename}) - Linux packages ({out_dir})")
    for path in produced:
        print(f"  {path.name}  {path.stat().st_size} bytes  sha256={_sha256(path)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
