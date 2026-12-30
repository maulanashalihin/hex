#!/usr/bin/env bash
# Build tinyasr (dkaraush/tinyasr, Apache-2.0) as a static library for the ASR
# shim's TinyASR backend (libs/hex_host/asr_shim.c). Installs libtinyasr.a and
# tinyasr.h into libs/hex_host/vendor/tinyasr/{lib,include}, mirroring the
# transcribe.cpp vendor bundle layout. The checkout is cached under .build/.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TINYASR_REV="${TINYASR_REV:-c2e03f26442ab2e4b9e14c3919a85eede2f86d84}"
SRC_DIR="$ROOT/.build/tinyasr-src-$TINYASR_REV"
OUT_DIR="$ROOT/libs/hex_host/vendor/tinyasr"
if [ ! -d "$SRC_DIR/.git" ]; then
  rm -rf "$SRC_DIR"
  git clone --quiet https://github.com/dkaraush/tinyasr.git "$SRC_DIR"
fi
git -C "$SRC_DIR" fetch --quiet origin "$TINYASR_REV" 2>/dev/null || true
git -C "$SRC_DIR" checkout --quiet "$TINYASR_REV"
command -v cargo >/dev/null 2>&1 || { echo "build-tinyasr.sh: cargo not found (install Rust to build libtinyasr)" >&2; exit 1; }
(cd "$SRC_DIR" && cargo build --release --features c-api --locked 2>/dev/null || cargo build --release --features c-api)
LIB=""
for cand in "$SRC_DIR/target/release/libtinyasr.a" "$HOME/.cargo/targets/release/libtinyasr.a"; do
  if [ -f "$cand" ]; then LIB="$cand"; break; fi
done
if [ -z "$LIB" ]; then
  LIB="$(find "$HOME/.cargo/targets" "$SRC_DIR/target" -name 'libtinyasr.a' -path '*release*' 2>/dev/null | head -n 1)"
fi
[ -n "$LIB" ] && [ -f "$LIB" ] || { echo "build-tinyasr.sh: libtinyasr.a not found after cargo build" >&2; exit 1; }
mkdir -p "$OUT_DIR/lib" "$OUT_DIR/include"
cp "$LIB" "$OUT_DIR/lib/libtinyasr.a"
cp "$SRC_DIR/include/tinyasr.h" "$OUT_DIR/include/tinyasr.h"
printf '%s\n' "$TINYASR_REV" > "$OUT_DIR/.rev"
echo "build-tinyasr.sh: installed $OUT_DIR/lib/libtinyasr.a (tinyasr $TINYASR_REV)"
