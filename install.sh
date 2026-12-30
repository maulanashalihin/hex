#!/bin/sh
# Hex Blood installer — macOS (Apple Silicon) only.
# Downloads the published GitHub release, verifies its SHA-256 checksum,
# installs Hex.app to /Applications, clears quarantine, and links the
# hex CLI into ~/.local/bin. Override the version with HEX_VERSION=vX.Y.Z,
# or the install directory with HEX_INSTALL_DIR=/some/dir.
set -eu

REPO="maulanashalihin/hex"
TAG="${HEX_VERSION:-v4.0.0-beta.36-blood.1}"
ASSET="Hex-unsigned.zip"
BASE="https://github.com/${REPO}/releases/download/${TAG}"
APP_NAME="Hex.app"
INSTALL_DIR="${HEX_INSTALL_DIR:-/Applications}"
TARGET="${INSTALL_DIR}/${APP_NAME}"

say() { printf '%s\n' "[hex] $*"; }
die() { printf '%s\n' "[hex] error: $*" >&2; exit 1; }

[ "$(uname -s)" = "Darwin" ] || die "Hex Blood is for macOS only (found $(uname -s))."
[ "$(uname -m)" = "arm64" ] || die "Hex Blood requires Apple Silicon (found $(uname -m)); Intel Macs are not supported by this build."

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT INT TERM

say "downloading ${ASSET} (${TAG})..."
curl -fsSL -o "${WORK}/${ASSET}" "${BASE}/${ASSET}"
curl -fsSL -o "${WORK}/SHA256SUMS" "${BASE}/SHA256SUMS"

say "verifying checksum..."
EXPECTED="$(awk -v a="$ASSET" '$2 == a {print $1}' "${WORK}/SHA256SUMS")"
[ -n "$EXPECTED" ] || die "no checksum entry for ${ASSET} in SHA256SUMS"
ACTUAL="$(shasum -a 256 "${WORK}/${ASSET}" | awk '{print $1}')"
[ "$EXPECTED" = "$ACTUAL" ] || die "checksum mismatch (expected ${EXPECTED}, got ${ACTUAL}) — refusing to install"

say "extracting..."
EXTRACT="${WORK}/extract"
mkdir -p "$EXTRACT"
ditto -x -k "${WORK}/${ASSET}" "$EXTRACT"
SRC="${EXTRACT}/${APP_NAME}"
[ -d "$SRC" ] || die "unexpected archive layout: ${APP_NAME} not found after extraction"

# Quit a running instance so the bundle can be replaced cleanly.
case "$TARGET" in
  /Applications/*) pkill -f "Hex.app/Contents/MacOS" >/dev/null 2>&1 || true ;;
esac

SUDO=""
[ -w "$INSTALL_DIR" ] || SUDO="sudo"
say "installing to ${TARGET}..."
# shellcheck disable=SC2086
$SUDO rm -rf "$TARGET"
# shellcheck disable=SC2086
$SUDO ditto "$SRC" "$TARGET"

xattr -dr com.apple.quarantine "$TARGET" >/dev/null 2>&1 || \
  # shellcheck disable=SC2086
  $SUDO xattr -dr com.apple.quarantine "$TARGET" >/dev/null 2>&1 || true

LSREG="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
[ -x "$LSREG" ] && "$LSREG" -f "$TARGET" >/dev/null 2>&1 || true

if [ -x "${SRC}/Contents/MacOS/hex" ]; then
  mkdir -p "${HOME}/.local/bin"
  ln -sf "$TARGET/Contents/MacOS/hex" "${HOME}/.local/bin/hex"
  say "CLI linked: ~/.local/bin/hex"
  case ":${PATH}:" in
    *":${HOME}/.local/bin:"*) ;;
    *) say "note: add ~/.local/bin to your PATH (e.g. echo 'export PATH=\"\$HOME/.local/bin:\$PATH\"' >> ~/.zprofile)" ;;
  esac
fi

say "installed Hex Blood ${TAG} to ${TARGET}"
say "open it with: open -a \"Hex\""
say "first run: grant Microphone, Accessibility and Input Monitoring, then download the TinyASR Indonesian model from the model picker (~30 MB)."
say "tip: your settings and history (~/Library/Application Support/hex, ~/.blood-hex) are preserved across installs."
