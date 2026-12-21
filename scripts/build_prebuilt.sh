#!/usr/bin/env sh
# v15: build local Linux release packages into prebuilt/ (git-ignored).
# Usage: sh scripts/build_prebuilt.sh [out_dir] [native_build_dir]
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
OUT="${1:-prebuilt/v15}"
NATIVE_DIR="${2:-native/build}"
cd "$ROOT"
python3 scripts/package_release.py --platform linux-x64 --native-dir "$NATIVE_DIR" --out "$OUT"
python3 scripts/package_linux.py --native-dir "$NATIVE_DIR" --out "$OUT"
cp RELEASE_NOTES.md "$OUT/RELEASE_NOTES.md"
python3 - "$OUT" <<'PY'
import hashlib, pathlib, sys
out = pathlib.Path(sys.argv[1])
lines = []
for path in sorted(out.iterdir()):
    if path.is_file() and path.name != "SHA256SUMS.txt":
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        lines.append(f"{digest}  {path.name}")
(out / "SHA256SUMS.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
PY
echo "prebuilt -> $ROOT/$OUT"
