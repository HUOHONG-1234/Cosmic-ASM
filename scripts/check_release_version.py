"""v12.1: assert that a release tag matches the version printed by `cosmic --version`.

Used by `.github/workflows/release.yml` so a tag `v4.1.0` can never publish
binaries that still call themselves `4.0.0`.

Usage::

    python scripts/check_release_version.py v4.1.0 --native-dir native/build
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="check release tag vs cosmic --version")
    parser.add_argument("tag", help="tag name, e.g. v4.1.0")
    parser.add_argument("--native-dir", default=str(_REPO_ROOT / "native" / "build"))
    args = parser.parse_args(argv)

    native = Path(args.native_dir)
    exe = native / ("cosmic.exe" if sys.platform == "win32" else "cosmic")
    if not exe.is_file():
        print(f"check_release_version: missing {exe}", file=sys.stderr)
        return 2
    out = subprocess.run([str(exe), "--version"], capture_output=True, text=True, timeout=60)
    line = (out.stdout or "").splitlines()[0] if out.stdout else ""
    match = re.search(r"cosmic\s+(\S+)\s+\(([^)]*)\)", line)
    if not match:
        print(f"check_release_version: cannot parse {line!r}", file=sys.stderr)
        return 1
    version = match.group(1)
    tag_version = args.tag[1:] if args.tag.startswith("v") else args.tag
    if tag_version != version:
        print(f"check_release_version: tag {args.tag} does not match cosmic {version}", file=sys.stderr)
        return 1
    print(f"check_release_version: {args.tag} == cosmic {version}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
