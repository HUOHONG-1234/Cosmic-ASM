#!/usr/bin/env sh
# Fetch the latest Cosmic ASM release bundle from GitHub Releases (v12.1).
# The repository only stores sources; binaries live in Releases.
#
#   sh scripts/get_cosmic.sh                # into ./cosmic-toolchain
#   sh scripts/get_cosmic.sh /opt/cosmic    # into a directory of your choice
set -eu

REPO="HUOHONG-1234/Cosmic-ASM"
DEST="${1:-cosmic-toolchain}"

case "$(uname -s)-$(uname -m)" in
  Linux-x86_64) platform="linux-x64" ;;
  *)
    echo "get_cosmic: only linux-x64 is supported by this script;" >&2
    echo "            on Windows run scripts/get_cosmic.ps1 instead." >&2
    exit 1
    ;;
esac

command -v curl >/dev/null 2>&1 || { echo "get_cosmic: curl is required" >&2; exit 1; }

api="https://api.github.com/repos/${REPO}/releases/latest"
asset_url=$(curl -fsSL "$api" \
  | grep -o '"browser_download_url": *"[^"]*"' \
  | sed 's/.*"\(https[^"]*\)"/\1/' \
  | grep -E "cosmic-[0-9][^/]*-${platform}\.tar\.gz$" \
  | head -n 1)

if [ -z "${asset_url:-}" ]; then
  echo "get_cosmic: no ${platform} asset in the latest release of ${REPO}" >&2
  exit 1
fi

echo "get_cosmic: downloading ${asset_url}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fL --retry 3 -o "$tmp/cosmic.tar.gz" "$asset_url"
mkdir -p "$DEST"
tar -xzf "$tmp/cosmic.tar.gz" -C "$DEST"
echo "get_cosmic: extracted into ${DEST}"
ls -1 "$DEST"
echo "Run: ${DEST}/cosmic --version"
