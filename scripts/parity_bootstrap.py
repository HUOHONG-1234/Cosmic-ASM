"""v12.2: bootstrap parity harness for the self-hosted compiler.

Pipeline being verified::

    stage0   native cosmicc (C)            compiles cosmicc.cos -> stage1.cbc
    stage1   cosmicvm stage1.cbc -- <in.cos>  compiles <in.cos>  -> out.cbc

Checks:

1. For every corpus file, stage0 and stage1 must produce **byte-identical** `.cbc`
   (both on success and, for negative cases, the same failure verdict).
2. With ``--self``: stage1 compiles ``cosmicc.cos`` itself -> stage2.cbc, and
   ``stage1.cbc == stage2.cbc`` (the fixed point of self-hosting).

Usage::

    python scripts/parity_bootstrap.py
    python scripts/parity_bootstrap.py --examples --self
    python scripts/parity_bootstrap.py --files a.cos b.cos --json
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_DEFAULT_ASM = _REPO_ROOT / "native" / "front" / "asm" / "cosmicc.cos"
_DEFAULT_CORPUS = _REPO_ROOT / "native" / "tests" / "bootstrap"


def _tool(native_dir: Path, name: str) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    candidate = native_dir / f"{name}{suffix}"
    if not candidate.is_file():
        raise SystemExit(f"parity_bootstrap: missing {candidate} (build the native toolchain first)")
    return candidate


def _run(cmd: list[str]) -> tuple[int, bytes, bytes]:
    proc = subprocess.run(cmd, capture_output=True, cwd=_REPO_ROOT, timeout=600)
    return proc.returncode, proc.stdout, proc.stderr


def _first_diff(a: bytes, b: bytes) -> str:
    limit = min(len(a), len(b))
    for i in range(limit):
        if a[i] != b[i]:
            return f"offset {i}: {a[i]:#04x} != {b[i]:#04x}"
    if len(a) != len(b):
        return f"length {len(a)} != {len(b)}"
    return "identical"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="stage0 (C) vs stage1 (.cos) compiler parity")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--asm", default=str(_DEFAULT_ASM), help="the self-hosted compiler source")
    parser.add_argument("--corpus", default=str(_DEFAULT_CORPUS), help="directory of .cos test files")
    parser.add_argument("--files", nargs="*", default=None, help="explicit source files (overrides the corpus)")
    parser.add_argument("--examples", action="store_true", help="also run every examples/*.cos")
    parser.add_argument("--self", dest="self_host", action="store_true",
                        help="also check the fixed point: stage1 compiles itself into stage2 == stage1")
    parser.add_argument("--opt", type=int, default=0, choices=(0, 1, 2, 3),
                        help="optimisation level passed to stage1 (-O0/-O1/-O2/-O3); 0 keeps byte parity")
    parser.add_argument("--semantic", action="store_true",
                        help="compare execution results (stdout + exit code) instead of bytes; "
                             "needed for -O1/-O2 where stage0 has no optimiser")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    if args.semantic and args.opt == 0:
        print("parity_bootstrap: --semantic is meant for --opt 1 or 2", file=sys.stderr)
        return 2

    native_dir = Path(args.native_dir).resolve()
    cosmicc = _tool(native_dir, "cosmicc")
    cosmicvm = _tool(native_dir, "cosmicvm")
    asm = Path(args.asm).resolve()
    if not asm.is_file():
        print(f"parity_bootstrap: missing {asm}", file=sys.stderr)
        return 2

    files: list[Path] = []
    if args.files:
        files = [Path(item).resolve() for item in args.files]
    else:
        corpus = Path(args.corpus).resolve()
        if corpus.is_dir():
            files = sorted(corpus.rglob("*.cos"))
    if args.examples:
        files.extend(sorted((_REPO_ROOT / "examples").glob("*.cos")))

    report: dict[str, object] = {"stage": {}, "files": []}
    failures: list[str] = []

    with tempfile.TemporaryDirectory(prefix="cosmic-bootstrap-") as temporary:
        work = Path(temporary)

        # --- stage0 compiles the self-hosted compiler into stage1.cbc ---
        stage1_cbc = work / "stage1.cbc"
        rc, out, err = _run([str(cosmicc), str(asm), "-o", str(stage1_cbc)])
        if rc != 0 or not stage1_cbc.is_file():
            message = err.decode("utf-8", "replace").strip() or out.decode("utf-8", "replace").strip()
            report["stage"] = {"stage1_built": False, "error": message}
            if args.json:
                print(json.dumps(report, indent=2))
            else:
                print("stage0 could not compile the self-hosted compiler:")
                print(message)
            return 1
        report["stage"] = {"stage1_built": True, "stage1_cbc": str(stage1_cbc),
                           "stage1_bytes": stage1_cbc.stat().st_size}

        stage1_args = [f"-O{args.opt}"] if args.opt else []
        semantic_skips = {
            "demo.cos": "runs the host `dir` command",
            "dll_status.cos": "prints a wall-clock counter",
            "monte_carlo_pi.cos": "uses random numbers",
            "csv_report.cos": "needs data/sales.csv relative to the working directory",
            "gui_hello.cos": "opens an interactive GUI window",
            "galgame_demo.cos": "opens an interactive GalGame window",
            # v16: interactive GalGame window
        }

        def compare(source: Path, tag: str) -> bool:
            ref = work / f"{tag}.ref.cbc"
            got = work / f"{tag}.got.cbc"
            rc0, _o0, e0 = _run([str(cosmicc), str(source), "-o", str(ref)])
            rc1, _o1, e1 = _run([str(cosmicvm), str(stage1_cbc), "--", *stage1_args,
                                 str(source), "-o", str(got)])
            ok0 = rc0 == 0 and ref.is_file()
            ok1 = rc1 == 0 and got.is_file()
            entry: dict[str, object] = {"file": source.name, "stage0_ok": ok0, "stage1_ok": ok1}
            if args.semantic:
                if source.name in semantic_skips:
                    entry["same"] = True
                    entry["skipped"] = semantic_skips[source.name]
                    return True
                if not (ok0 and ok1):
                    text0 = (e0 or _o0).decode("utf-8", "replace").strip()
                    text1 = (e1 or _o1).decode("utf-8", "replace").strip()
                    if not ok0 and not ok1 and text0 == text1:
                        entry["same"] = True
                        entry["negative"] = True
                        return True
                    entry["same"] = False
                    entry["stage0_message"] = text0[:400]
                    entry["stage1_message"] = text1[:400]
                    failures.append(f"{source.name}: compile failed (stage0_ok={ok0}, stage1_ok={ok1})")
                    return False
                run0 = subprocess.run([str(cosmicvm), str(ref)], capture_output=True, cwd=_REPO_ROOT, timeout=600)
                run1 = subprocess.run([str(cosmicvm), str(got)], capture_output=True, cwd=_REPO_ROOT, timeout=600)
                out0 = run0.stdout.replace(b"\r\n", b"\n")
                out1 = run1.stdout.replace(b"\r\n", b"\n")
                same = out0 == out1 and run0.returncode == run1.returncode
                entry["same"] = same
                entry["bytes_stage0"] = ref.stat().st_size
                entry["bytes_stage1"] = got.stat().st_size
                if not same:
                    entry["detail"] = (
                        f"rc {run0.returncode} vs {run1.returncode}; "
                        f"stdout {len(out0)} vs {len(out1)} bytes"
                    )
                    failures.append(f"{source.name}: behaviour differs ({entry['detail']})")
                    return False
                return True
            if ok0 and ok1:
                ref_bytes, got_bytes = ref.read_bytes(), got.read_bytes()
                entry["same"] = ref_bytes == got_bytes
                entry["bytes"] = len(ref_bytes)
                if ref_bytes != got_bytes:
                    entry["diff"] = _first_diff(ref_bytes, got_bytes)
                    failures.append(f"{source.name}: {entry['diff']}")
                    return False
                return True
            # negative case: both must fail; diagnostics must match textually
            text0 = (e0 or _o0).decode("utf-8", "replace").strip()
            text1 = (e1 or _o1).decode("utf-8", "replace").strip()
            entry["same"] = (not ok0) and (not ok1) and text0 == text1
            if not entry["same"]:
                entry["stage0_message"] = text0[:400]
                entry["stage1_message"] = text1[:400]
                failures.append(f"{source.name}: diagnostics differ")
                return False
            return True

        for index, source in enumerate(files):
            entry_ok = compare(source, f"case{index}")
            entry = {"file": source.name, "same": entry_ok}
            report["files"].append(entry)
            print(f"  {'OK  ' if entry_ok else 'FAIL'} {source.name}")

        if args.self_host:
            stage2_cbc = work / "stage2.cbc"
            rc, out, err = _run([str(cosmicvm), str(stage1_cbc), "--", str(asm), "-o", str(stage2_cbc)])
            if rc != 0 or not stage2_cbc.is_file():
                message = err.decode("utf-8", "replace").strip()
                report["self"] = {"ok": False, "error": message}
                failures.append(f"stage1 could not compile itself: {message[:200]}")
                print("  FAIL self-host: stage1 failed")
            else:
                same = stage1_cbc.read_bytes() == stage2_cbc.read_bytes()
                report["self"] = {"ok": same, "stage2_bytes": stage2_cbc.stat().st_size,
                                  "same": same}
                if not same:
                    failures.append("self-host: stage2 != stage1: " +
                                    _first_diff(stage1_cbc.read_bytes(), stage2_cbc.read_bytes()))
                print(f"  {'OK  ' if same else 'FAIL'} self-host (stage2 == stage1)")

    report["ok"] = not failures
    report["failures"] = failures
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(f"bootstrap parity: {len(files)} file(s), "
              f"{'all identical' if not failures else str(len(failures)) + ' mismatch(es)'}")
        for item in failures:
            print(f"  - {item}", file=sys.stderr)
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
