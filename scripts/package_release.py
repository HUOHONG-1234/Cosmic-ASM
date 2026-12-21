"""v12.1: build the release archives that ship *outside* the repository.

The repository only contains sources. Compiled artefacts (toolchain binaries,
the embeddable VM library, headers) are packaged into release archives and
published as GitHub Releases by `.github/workflows/release.yml`.

Usage::

    python scripts/package_release.py --platform win-x64 --out dist
    python scripts/package_release.py --platform linux-x64 --out dist
    python scripts/package_release.py --platform win-x64 --embed-only

Produces (into ``--out``):

* ``cosmic-<version>-<platform>.zip|tar.gz``        toolchain + SDK (libcosmic_core + headers) + docs
* ``cosmic-embed-<version>-<platform>.zip|tar.gz``  header + static/shared lib + CMake config + example
* ``SHA256SUMS.txt``                                sha256 of every archive above

The local ``prebuilt/`` directory (ignored by git) is the recommended staging
area for release assets; GitHub Releases remains the publishing channel.

The version and codename are read from ``cosmic --version`` (no hardcoded
version strings here).
"""

from __future__ import annotations

import argparse
import hashlib
import io
import re
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
# v12.2: all documentation is merged into README-syntax.md (README.md is the entry page)
_DOC_FILES = ["README-syntax.md", "RELEASE_NOTES.md"]
# deterministic timestamps so two runs on the same inputs produce identical archives
_FIXED_DATE = (2026, 1, 1, 0, 0, 0)

_EMBED_README = """\
# Cosmic ASM — embeddable VM ({version}, {platform})

This bundle contains the v12.1 embeddable virtual machine (VM layer only, no
compiler front-end).

* `include/cosmic/vm.h` — the whole public C API (C99, no dependencies)
* `lib/` — static and/or shared library (`cosmic_vm`)
* `lib/cmake/cosmic_vm/cosmic_vmConfig.cmake` — `find_package(cosmic_vm)`
* `examples/embed_demo.c` — minimal host program

## Quick start

Compile a program to portable bytecode (the same `.cbc` runs on every platform):

```sh
cosmic build program.cos -o program.cbc
```

Run it from your own C program:

```c
#include "cosmic/vm.h"

CosmicVm *vm = cosmic_vm_new();
CosmicHooks hooks = {{ NULL, on_write, NULL, NULL }};
cosmic_vm_set_hooks(vm, &hooks);
cosmic_vm_register(vm, "host_add", host_add, NULL);
cosmic_vm_load_file(vm, "program.cbc");
cosmic_vm_run(vm, NULL);
cosmic_vm_free(vm);
```

Build the demo (Linux):

```sh
cc embed_demo.c -I../include -L../lib -lcosmic_vm -o embed_demo
LD_LIBRARY_PATH=../lib ./embed_demo program.cbc
```

Build the demo (Windows, MinGW):

```bat
gcc embed_demo.c -I..\\include ..\\lib\\libcosmic_vm.a -o embed_demo.exe
embed_demo.exe program.cbc
```

See README-syntax.md in the toolchain archive for the full API tour.
"""


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _detect_platform() -> str:
    if sys.platform == "win32":
        return "win-x64"
    if sys.platform.startswith("linux"):
        return "linux-x64"
    raise SystemExit(f"package_release: unsupported build platform {sys.platform!r}")


def _tool_names(platform: str) -> list[str]:
    suffix = ".exe" if platform == "win-x64" else ""
    names = [f"cosmic{suffix}", f"cosmicc{suffix}", f"cosmicvm{suffix}", f"cosp{suffix}"]
    if platform == "win-x64":
        names.append(f"cosmic-setup{suffix}")
    return names


def _find_tool(native_dir: Path, name: str) -> Path | None:
    for candidate in (native_dir / name, native_dir / "installer" / name):
        if candidate.is_file():
            return candidate
    return None


def _read_version(native_dir: Path, platform: str) -> tuple[str, str]:
    suffix = ".exe" if platform == "win-x64" else ""
    cosmic = native_dir / f"cosmic{suffix}"
    if not cosmic.is_file():
        raise SystemExit(f"package_release: missing {cosmic}")
    out = subprocess.run([str(cosmic), "--version"], capture_output=True, text=True, timeout=60)
    line = (out.stdout or "").splitlines()[0] if out.stdout else ""
    match = re.search(r"cosmic\s+(\S+)\s+\(([^)]*)\)", line)
    if not match:
        raise SystemExit(f"package_release: cannot parse version from {line!r}")
    return match.group(1), match.group(2).strip()


def _add_bytes(entries: list[tuple[str, bytes]], name: str, data: bytes) -> None:
    entries.append((name, data))


def _write_archive(path: Path, entries: list[tuple[str, bytes]]) -> None:
    entries = sorted(entries, key=lambda item: item[0])
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            for name, data in entries:
                info = zipfile.ZipInfo(name, date_time=_FIXED_DATE)
                info.external_attr = 0o644 << 16
                zf.writestr(info, data)
    else:
        with tarfile.open(path, "w:gz", format=tarfile.PAX_FORMAT) as tf:
            for name, data in entries:
                info = tarfile.TarInfo(name)
                info.size = len(data)
                info.mtime = 0
                base = name.rpartition("/")[2]
                info.mode = 0o755 if base in {
                    "cosmic", "cosmicc", "cosmicvm", "cosp"} or ".so" in base else 0o644
                tf.addfile(info, io.BytesIO(data))


def _archive_ext(platform: str) -> str:
    return ".zip" if platform == "win-x64" else ".tar.gz"


def build_toolchain(native_dir: Path, platform: str, version: str) -> list[tuple[str, bytes]]:
    entries: list[tuple[str, bytes]] = []
    missing = []
    for name in _tool_names(platform):
        found = _find_tool(native_dir, name)
        if not found:
            missing.append(name)
            continue
        _add_bytes(entries, name, found.read_bytes())
    if missing:
        raise SystemExit(f"package_release: missing build outputs: {', '.join(missing)}")
    for rel, arc in (("LICENSE", "LICENSE"), ("README.md", "README.md")):
        src = _REPO_ROOT / rel
        if src.is_file():
            _add_bytes(entries, arc, src.read_bytes())
    for doc in _DOC_FILES:
        src = _REPO_ROOT / doc
        if src.is_file():
            _add_bytes(entries, doc, src.read_bytes())
    _add_toolchain_sdk(entries, native_dir, platform)
    return entries


def _add_toolchain_sdk(entries: list[tuple[str, bytes]], native_dir: Path, platform: str) -> None:
    """v15: ship the full-stack embedding SDK alongside the CLI binaries."""
    core_name = "libcosmic_core.dll" if platform == "win-x64" else "libcosmic_core.so"
    core = native_dir / core_name
    if core.is_file():
        _add_bytes(entries, f"lib/{core_name}", core.read_bytes())
    if platform == "win-x64":
        vm = native_dir / "cosmic_vm.dll"
        if vm.is_file():
            _add_bytes(entries, "lib/cosmic_vm.dll", vm.read_bytes())
    else:
        vm_soname = native_dir / "libcosmic_vm.so.1"
        vm_link = native_dir / "libcosmic_vm.so"
        if vm_soname.is_file():
            data = vm_soname.read_bytes()
            _add_bytes(entries, "lib/libcosmic_vm.so.1", data)
            _add_bytes(entries, "lib/libcosmic_vm.so", data)
        elif vm_link.is_file():
            data = vm_link.read_bytes()
            _add_bytes(entries, "lib/libcosmic_vm.so", data)
            _add_bytes(entries, "lib/libcosmic_vm.so.1", data)
    for header in ("vm.h", "runtime.h", "ide.h"):
        src = _REPO_ROOT / "native" / "include" / "cosmic" / header
        if src.is_file():
            _add_bytes(entries, f"include/cosmic/{header}", src.read_bytes())
    demo = _REPO_ROOT / "native" / "embed" / "embed_session_demo.c"
    if demo.is_file():
        _add_bytes(entries, "examples/embed_session_demo.c", demo.read_bytes())


def build_embed(native_dir: Path, platform: str, version: str) -> list[tuple[str, bytes]]:
    entries: list[tuple[str, bytes]] = []
    header = _REPO_ROOT / "native" / "include" / "cosmic" / "vm.h"
    if not header.is_file():
        raise SystemExit(f"package_release: missing {header}")

    if platform == "win-x64":
        static_name, shared_name, implib_name = "libcosmic_vm.a", "cosmic_vm.dll", "libcosmic_vm.dll.a"
    else:
        static_name, shared_name, implib_name = "libcosmic_vm.a", "libcosmic_vm.so", ""

    _add_bytes(entries, "include/cosmic/vm.h", header.read_bytes())

    libs = [shared_name] + ([static_name] if static_name else []) + ([implib_name] if implib_name else [])
    found_any = False
    for lib in libs:
        src = native_dir / lib
        if src.is_file():
            _add_bytes(entries, f"lib/{lib}", src.read_bytes())
            if lib == shared_name:
                found_any = True
    if not found_any:
        raise SystemExit(f"package_release: missing {shared_name} in {native_dir} (build cosmic_vm_shared first)")
    if not (native_dir / static_name).is_file():
        print(f"package_release: note: {static_name} not built (no archiver?) - "
              f"the embed bundle carries the shared library only", file=sys.stderr)

    config_template = _REPO_ROOT / "native" / "cmake" / "cosmic_vmConfig.cmake.in"
    config = config_template.read_text(encoding="utf-8")
    config = (config
              .replace("@COSMIC_VM_VERSION@", version)
              .replace("@COSMIC_VM_STATIC@", static_name)
              .replace("@COSMIC_VM_SHARED@", shared_name)
              .replace("@COSMIC_VM_IMPLIB@", implib_name))
    _add_bytes(entries, "lib/cmake/cosmic_vm/cosmic_vmConfig.cmake", config.encode("utf-8"))

    demo = _REPO_ROOT / "native" / "embed" / "embed_demo.c"
    if demo.is_file():
        _add_bytes(entries, "examples/embed_demo.c", demo.read_bytes())
    readme = _EMBED_README.format(version=version, platform=platform)
    _add_bytes(entries, "README.md", readme.encode("utf-8"))
    license_path = _REPO_ROOT / "LICENSE"
    if license_path.is_file():
        _add_bytes(entries, "LICENSE", license_path.read_bytes())
    for doc in _DOC_FILES:
        src = _REPO_ROOT / doc
        if src.is_file():
            _add_bytes(entries, doc, src.read_bytes())
    return entries


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="package Cosmic ASM release archives")
    parser.add_argument("--platform", choices=["win-x64", "linux-x64"], default=None,
                        help="target platform of the built binaries (default: this machine)")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"),
                        help="directory holding the built binaries (default: native/build)")
    parser.add_argument("--out", default=str(_REPO_ROOT / "dist"),
                        help="output directory (default: dist/, ignored by git)")
    parser.add_argument("--version", default=None, help="override the version parsed from cosmic --version")
    parser.add_argument("--embed-only", action="store_true", help="only build the embed bundle")
    args = parser.parse_args(argv)

    platform = args.platform or _detect_platform()
    native_dir = Path(args.native_dir).resolve()
    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    detected_version, codename = _read_version(native_dir, platform)
    version = args.version or detected_version
    ext = _archive_ext(platform)

    produced: list[Path] = []
    if not args.embed_only:
        toolchain = out_dir / f"cosmic-{version}-{platform}{ext}"
        _write_archive(toolchain, build_toolchain(native_dir, platform, version))
        produced.append(toolchain)

    embed = out_dir / f"cosmic-embed-{version}-{platform}{ext}"
    _write_archive(embed, build_embed(native_dir, platform, version))
    produced.append(embed)

    sums = out_dir / "SHA256SUMS.txt"
    existing = {}
    if sums.is_file():
        for line in sums.read_text(encoding="utf-8").splitlines():
            parts = line.split()
            if len(parts) == 2:
                existing[parts[1]] = parts[0]
    for path in produced:
        existing[path.name] = _sha256(path)
    sums.write_text("".join(f"{existing[name]}  {name}\n" for name in sorted(existing)), encoding="utf-8")

    print(f"cosmic {version} ({codename}) - {platform}")
    for path in produced:
        print(f"  {path.name}  {path.stat().st_size} bytes  sha256={existing[path.name]}")
    print(f"  {sums.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
