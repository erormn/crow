#!/usr/bin/env sh
set -eu

REPO="erorndev/crow"
INSTALL_DIR="${CROW_INSTALL_DIR:-$HOME/.local/bin}"
VERSION="${CROW_VERSION:-latest}"

OS="$(uname -s)"
ARCH="$(uname -m)"

case "$OS" in
    Linux)
        case "$ARCH" in
            x86_64|amd64) ASSET="crow-linux-x86_64.tar.gz" ;;
            *) echo "Unsupported Linux architecture: $ARCH" >&2; exit 1 ;;
        esac
        ;;
    Darwin)
        case "$ARCH" in
            arm64|aarch64) ASSET="crow-macos-arm64.tar.gz" ;;
            *) echo "Unsupported macOS architecture: $ARCH" >&2; exit 1 ;;
        esac
        ;;
    *)
        echo "Unsupported OS: $OS" >&2
        exit 1
        ;;
esac

if [ "$VERSION" = "latest" ]; then
    BASE_URL="https://github.com/$REPO/releases/latest/download"
else
    BASE_URL="https://github.com/$REPO/releases/download/$VERSION"
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM

echo "Downloading $ASSET..."
curl -fsSL "$BASE_URL/$ASSET" -o "$TMP_DIR/$ASSET"
curl -fsSL "$BASE_URL/SHA256SUMS.txt" -o "$TMP_DIR/SHA256SUMS.txt"

EXPECTED_LINE="$(grep -E "[[:space:]]\*?${ASSET}\$" "$TMP_DIR/SHA256SUMS.txt" | head -n 1 || true)"
if [ -z "$EXPECTED_LINE" ]; then
    echo "Could not find checksum for $ASSET in SHA256SUMS.txt" >&2
    exit 1
fi
EXPECTED_HASH="$(printf '%s' "$EXPECTED_LINE" | awk '{print $1}' | tr '[:upper:]' '[:lower:]')"

if command -v sha256sum >/dev/null 2>&1; then
    ACTUAL_HASH="$(sha256sum "$TMP_DIR/$ASSET" | awk '{print $1}' | tr '[:upper:]' '[:lower:]')"
elif command -v shasum >/dev/null 2>&1; then
    ACTUAL_HASH="$(shasum -a 256 "$TMP_DIR/$ASSET" | awk '{print $1}' | tr '[:upper:]' '[:lower:]')"
else
    echo "Neither sha256sum nor shasum found" >&2
    exit 1
fi

if [ "$ACTUAL_HASH" != "$EXPECTED_HASH" ]; then
    echo "Checksum verification failed for $ASSET (expected $EXPECTED_HASH, got $ACTUAL_HASH)" >&2
    exit 1
fi
echo "Verified SHA256 checksum."

mkdir -p "$INSTALL_DIR"
tar -xzf "$TMP_DIR/$ASSET" -C "$INSTALL_DIR"
chmod +x "$INSTALL_DIR/crow"

echo "Installed crow to $INSTALL_DIR/crow"
case ":${PATH}:" in
    *":$INSTALL_DIR:"*) ;;
    *) echo "Add $INSTALL_DIR to your PATH to run 'crow' from anywhere." ;;
esac
