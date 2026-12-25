#!/usr/bin/env python3
"""Pack a .cos program into one self-contained Windows x64 exe (embedded VM).

    python scripts/pack_single_exe.py badapple.cos --out dist/BadApple.exe ^
        --asset examples/badapple_frames=examples/badapple_frames ^
        --asset examples/badapple.wav=examples/badapple.wav

Steps: compile the source to CBC2 (`cosmic build`), pack the assets into a
"CPK1" blob, turn both into C arrays with `embed_tool`, then compile
`native/embed/embed_pack.c` plus the embed-VM sources into a single static exe.
The recipient needs nothing else: no toolchain, no dll, no asset files.
"""
import argparse
import os
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NATIVE = ROOT / "native"

EMBED_SOURCES = [
    "embed/cosmic_vm.c",
    "vm/vm.c", "vm/value.c", "vm/builtins.c", "vm/dll.c", "vm/task.c", "vm/jit.c",
    "vm/numloop.c", "vm/numloop_codegen.c", "vm/nir.c", "vm/pbqp.c", "vm/feedback.c",
    "vm/v22loop.c",
    "arch/x64.c", "arch/cpu.c",
    "back/disasm.c",
]
GLOBS = ["common/*.c", "crypto/*.c", "gui/*.c"]
EXTRA = ["isa/cbc.c", "isa/typeinfo.c"]
INCLUDE_DIRS = ["include", "common", "isa", "front", "vm", "gui", "cosp", "arch", "back", "crypto"]


def embed_sources() -> list[Path]:
    files = [NATIVE / rel for rel in EMBED_SOURCES + EXTRA]
    for pattern in GLOBS:
        files.extend(sorted(NATIVE.glob(pattern)))
    missing = [f for f in files if not f.is_file()]
    if missing:
        sys.exit("pack_single_exe: missing sources: " + ", ".join(map(str, missing)))
    return files


def collect_assets(specs: list[str]) -> list[tuple[str, Path]]:
    """[(relative path inside the pack, source file)]"""
    entries: list[tuple[str, Path]] = []
    for spec in specs:
        if "=" in spec:
            src, dest = spec.split("=", 1)
        else:
            src, dest = spec, ""
        srcp = Path(src).resolve()
        if not srcp.exists():
            sys.exit(f"pack_single_exe: asset not found: {srcp}")
        if srcp.is_dir():
            dest_dir = (dest or srcp.name).strip("/\\")
            for f in sorted(srcp.rglob("*")):
                if f.is_file():
                    rel = f.relative_to(srcp).as_posix()
                    entries.append((f"{dest_dir}/{rel}", f))
        else:
            dest_file = (dest or srcp.name).strip("/\\")
            entries.append((dest_file, srcp))
    return entries


def write_asset_pack(path: Path, entries: list[tuple[str, Path]]) -> None:
    with open(path, "wb") as out:
        out.write(b"CPK1")
        out.write(struct.pack("<I", len(entries)))
        for rel, f in entries:
            raw = rel.encode("utf-8")
            data = f.read_bytes()
            out.write(struct.pack("<I", len(raw)))
            out.write(raw)
            out.write(struct.pack("<I", len(data)))
            out.write(data)


def run(cmd: list[str], cwd: Path | None = None) -> None:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    proc = subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None)
    if proc.returncode != 0:
        sys.exit(f"pack_single_exe: command failed with exit code {proc.returncode}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", help=".cos source file")
    ap.add_argument("--out", required=True, help="output .exe path")
    ap.add_argument("--asset", action="append", default=[], metavar="SRC[=DEST]",
                    help="file or directory to embed (DEST is the relative path inside the pack)")
    ap.add_argument("--work", default=str(NATIVE / "build" / "pack"), help="intermediate build directory")
    ap.add_argument("--cosmic", default=str(NATIVE / "build" / "cosmic.exe"))
    ap.add_argument("--embed-tool", default=str(NATIVE / "build" / "embed_tool.exe"))
    ap.add_argument("--cc", default="gcc")
    ap.add_argument("--opt", default="-O2", help="bytecode optimisation flag (default -O2)")
    args = ap.parse_args()

    src = Path(args.source).resolve()
    if not src.is_file():
        sys.exit(f"pack_single_exe: source not found: {src}")
    out_exe = Path(args.out).resolve()
    out_exe.parent.mkdir(parents=True, exist_ok=True)
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)

    cbc = work / "program.cbc"
    run([args.cosmic, "build", str(src), "-o", str(cbc), args.opt], cwd=src.parent)

    entries = collect_assets(args.asset)
    pack = work / "assets.cpk"
    write_asset_pack(pack, entries)
    print(f"packed {len(entries)} asset files ({pack.stat().st_size} bytes)", flush=True)

    payload_inc = work / "pack_payload.inc"
    run([args.embed_tool, str(payload_inc),
         f"program={cbc}", f"assets={pack}"])

    cmd: list[str] = [args.cc, "-O2", "-s", "-static", "-Wl,--stack,33554432",
                      "-D__USE_MINGW_ANSI_STDIO=1",
                      "-o", str(out_exe)]
    for inc in INCLUDE_DIRS:
        cmd.append("-I" + str(NATIVE / inc))
    cmd.append("-I" + str(work))
    cmd.append(str(NATIVE / "embed" / "embed_pack.c"))
    cmd.extend(str(f) for f in embed_sources())
    run(cmd)
    print(f"output: {out_exe} ({out_exe.stat().st_size} bytes)", flush=True)


if __name__ == "__main__":
    main()
