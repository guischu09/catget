#!/usr/bin/env bash
# Install catg. Works from a checkout (uses ./dist) or piped from curl
# (downloads the binary from GitHub):
#   curl -fsSL https://raw.githubusercontent.com/guischu09/catget/main/install.sh | bash
set -euo pipefail

REPO_RAW="${REPO_RAW:-https://raw.githubusercontent.com/guischu09/catget/main}"
PREFIX="${PREFIX:-$HOME/.local/bin}"

case "$(uname -m)" in
    x86_64|amd64)  arch=amd64 ;;
    aarch64|arm64) arch=arm64 ;;
    *) echo "Unsupported architecture: $(uname -m)" >&2; exit 1 ;;
esac

name="catg-linux-$arch"
binary=""

# Local checkout: BASH_SOURCE is empty when the script is piped into bash.
if [[ -n "${BASH_SOURCE[0]:-}" && -f "${BASH_SOURCE[0]}" ]]; then
    src_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)/dist"
    [[ -f "$src_dir/$name" ]] && binary="$src_dir/$name"
fi

if [[ -z "$binary" ]]; then
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    binary="$tmp/$name"
    url="$REPO_RAW/dist/$name"
    echo "Downloading $url"
    if command -v curl >/dev/null; then
        curl -fsSL -o "$binary" "$url"
    elif command -v wget >/dev/null; then
        wget -qO "$binary" "$url"
    else
        echo "Need curl or wget to download $url" >&2; exit 1
    fi
fi

# Use sudo only if we can't write to the destination directory.
if [[ -d "$PREFIX" && -w "$PREFIX" ]] || mkdir -p "$PREFIX" 2>/dev/null; then
    sudo=""
else
    sudo="sudo"
    echo "Destination $PREFIX requires elevated privileges."
fi

echo "Installing $binary → $PREFIX/catg"
$sudo install -D -m 0755 "$binary" "$PREFIX/catg"

echo "Installed: $PREFIX/catg"
case ":$PATH:" in
    *":$PREFIX:"*) ;;
    *) echo "Note: $PREFIX is not in your PATH." ;;
esac
