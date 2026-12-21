"""v13 cryptography throughput benchmark driver.

Runs the `crypto_bench` native harness and prints a table (or JSON with
``--json``).

Usage::

    python scripts/bench_crypto.py [--native-dir native/build] [--json]
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="v13 cryptography throughput benchmark")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    native_dir = Path(args.native_dir)
    exe = native_dir / ("crypto_bench.exe" if os.name == "nt" else "crypto_bench")
    if not exe.is_file():
        raise SystemExit(f"bench_crypto: missing {exe}; build native/ first")

    completed = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    if completed.returncode != 0:
        raise SystemExit(f"bench_crypto: harness failed ({completed.returncode}): {completed.stderr}")

    results = []
    for line in completed.stdout.splitlines():
        parts = line.split("\t")
        if len(parts) != 3:
            continue
        name, value, unit = parts
        results.append({"name": name, "value": float(value), "unit": unit})

    if args.json:
        print(json.dumps({"results": results}, ensure_ascii=False, indent=2))
        return 0

    print("== v13 cryptography benchmark ==")
    width = max((len(item["name"]) for item in results), default=10)
    for item in results:
        print(f"  {item['name']:<{width}}  {item['value']:>10.2f}  {item['unit']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
