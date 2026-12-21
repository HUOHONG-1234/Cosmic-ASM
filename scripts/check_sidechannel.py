"""v13 side-channel self-assessment.

Two layers of checks:

1. Source-level checks (static): constant-time helpers really use volatile
   wipes / masks, AES has no S-box lookup tables, `random_secure` /
   `random_bytes` no longer call libc `rand()`, and `kill -force` wipes storage
   in the VM.

2. Dynamic timing checks: runs the `sc_timing` native harness, which performs
   interleaved cycle-count measurements for pairs of secret-dependent input
   classes and reports Welch's t statistic (|t| < 4.5 is the usual pass bar).

Usage::

    python scripts/check_sidechannel.py [--native-dir native/build] [--json]
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_CRYPTO_DIR = _REPO_ROOT / "native" / "crypto"


def source_checks() -> list[dict[str, object]]:
    checks: list[dict[str, object]] = []

    def add(name: str, passed: bool, detail: str) -> None:
        checks.append({"name": name, "pass": bool(passed), "detail": detail})

    ct_c = (_CRYPTO_DIR / "ct.c").read_text(encoding="utf-8")
    add(
        "ct.c: cosmic_secure_zero uses volatile pointer",
        "volatile unsigned char" in ct_c,
        "volatile unsigned char *v = (volatile unsigned char *)p",
    )
    add(
        "ct.c: cosmic_ct_equal has no early-exit branch",
        re.search(r"cosmic_ct_equal\b[\s\S]*?return", ct_c) is not None
        and "break" not in ct_c
        and "if (" not in ct_c.split("cosmic_ct_equal(")[2].split("}")[0],
        "full-length XOR/OR accumulation, single mask-based return",
    )
    add(
        "ct.c: cosmic_ct_compare accumulates with masks (no branches)",
        "lt |=" in ct_c and "gt |=" in ct_c and "return (int)gt - (int)lt" in ct_c,
        "branchless first-difference accumulator",
    )

    aes_c = (_CRYPTO_DIR / "aes.c").read_text(encoding="utf-8")
    add(
        "aes.c: no 256-entry lookup tables (bitsliced Boyar-Peralta S-box)",
        "[256]" not in aes_c and "[256]" not in aes_c.replace(" ", ""),
        "S-box evaluated by aes_sbox_planes() over 8 bit planes",
    )
    add(
        "aes.c: no secret-indexed byte tables",
        "sbox[" not in aes_c and "SBOX[" not in aes_c,
        "no S-box array indexing",
    )

    builtins_c = (_REPO_ROOT / "native" / "vm" / "builtins.c").read_text(encoding="utf-8")
    # All rand() uses must be confined to bi_rag_range (documented non-crypto).
    rag_match = re.search(r"static Value bi_rag_range\b[\s\S]*?\n\}", builtins_c)
    rag_body = rag_match.group(0) if rag_match else ""
    rand_in_rag = rag_body.count("rand(")
    rand_total = len(re.findall(r"\brand\s*\(", builtins_c))
    add(
        "builtins.c: rand() only inside bi_rag_range (non-cryptographic)",
        rand_in_rag > 0 and rand_in_rag == rand_total,
        f"rand( occurrences: {rand_total}, inside bi_rag_range: {rand_in_rag}",
    )
    add(
        "builtins.c: random_secure uses cosmic_random_uniform (rejection sampling)",
        "cosmic_random_uniform" in builtins_c and "OS randomness unavailable" in builtins_c,
        "random_secure -> cosmic_random_uniform",
    )
    add(
        "builtins.c: random_bytes uses cosmic_random_bytes",
        "cosmic_random_bytes(b->data" in builtins_c,
        "random_bytes -> cosmic_random_bytes",
    )

    rng_c = (_CRYPTO_DIR / "rng.c").read_text(encoding="utf-8")
    add(
        "rng.c: OS CSPRNG on Windows (BCryptGenRandom / SystemFunction036)",
        "BCryptGenRandom" in rng_c and "SystemFunction036" in rng_c,
        "bcrypt.dll loaded dynamically, advapi32 fallback",
    )
    add(
        "rng.c: OS CSPRNG on POSIX (getrandom / /dev/urandom)",
        "getrandom(" in rng_c and "/dev/urandom" in rng_c,
        "getrandom(2) loop with /dev/urandom fallback",
    )
    add(
        "rng.c: no libc rand()/random() fallback",
        not re.search(r"\b(rand|random|srand)\s*\(", rng_c),
        "no weak fallback PRNG",
    )

    curve_c = (_CRYPTO_DIR / "curve25519.c").read_text(encoding="utf-8")
    add(
        "curve25519.c: X25519 uses masked cswap ladder",
        "fe_cswap" in curve_c and "swap ^= kt" in curve_c,
        "Montgomery ladder with branchless fe_cswap",
    )
    add(
        "curve25519.c: Ed25519 scalar mult uses double-and-add-always + cmov",
        "ed_cmov" in curve_c and "double-and-add-always" in curve_c,
        "fixed 256-bit loop, masked conditional move",
    )

    vm_c = (_REPO_ROOT / "native" / "vm" / "vm.c").read_text(encoding="utf-8")
    add(
        "vm.c: kill -force wipes value storage with cosmic_secure_zero",
        "vm_wipe_value" in vm_c and "cosmic_secure_zero(v.u.s" in vm_c
        and "if (force) vm_wipe_value(v->value)" in vm_c,
        "OP_KILL force=1 -> vm_wipe_value (text/bytes/array/record)",
    )
    return checks


def run_timing(native_dir: Path) -> dict[str, object] | None:
    exe = native_dir / ("sc_timing.exe" if os.name == "nt" else "sc_timing")
    if not exe.is_file():
        return None
    completed = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    try:
        report = json.loads(completed.stdout)
    except json.JSONDecodeError as error:
        raise SystemExit(f"check_sidechannel: cannot parse sc_timing output: {error}\n{completed.stdout[:500]}")
    report["returncode"] = completed.returncode
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="v13 side-channel self-assessment")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--json", action="store_true", help="print machine-readable JSON only")
    args = parser.parse_args(argv)

    checks = source_checks()
    timing = run_timing(Path(args.native_dir))
    source_ok = all(bool(item["pass"]) for item in checks)
    timing_ok = timing is not None and bool(timing.get("ok"))
    overall = source_ok and timing_ok

    if args.json:
        print(json.dumps({
            "ok": overall,
            "source_checks": checks,
            "timing": timing,
        }, ensure_ascii=False, indent=2))
        return 0 if overall else 1

    print("== v13 side-channel self-assessment ==")
    print("\n[source checks]")
    for item in checks:
        mark = "PASS" if item["pass"] else "FAIL"
        print(f"  [{mark}] {item['name']}")
        if not item["pass"]:
            print(f"         {item['detail']}")

    print("\n[timing checks: Welch t (threshold |t| < 4.5)]")
    if timing is None:
        print("  [SKIP] sc_timing binary not found (build native/ first)")
    else:
        for item in timing.get("tests", []):
            mark = "PASS" if item.get("pass") else "FAIL"
            print(
                f"  [{mark}] {item['name']}: t = {item['t']:+.3f} "
                f"(mean {item['mean_a']:.1f} vs {item['mean_b']:.1f} {item['unit']}, n={item['samples']})"
            )
        print(f"  timing ok: {timing.get('ok')}")

    print(f"\noverall: {'PASS' if overall else 'FAIL'}")
    return 0 if overall else 1


if __name__ == "__main__":
    raise SystemExit(main())
