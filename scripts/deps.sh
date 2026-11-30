#!/usr/bin/env bash
# Fetches libopus (checksum pinned) and builds it as a static library.
#   ./scripts/deps.sh [host-triple]     e.g. aarch64-linux-gnu; default: native
# Prints the install prefix. Everything lands under build/deps/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
VERSION=1.5.2
SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
URL="https://downloads.xiph.org/releases/opus/opus-$VERSION.tar.gz"

HOST="${1:-}"
NAME="${HOST:-native-$(uname -s)-$(uname -m)}"
DEPS="$REPO_ROOT/build/deps"
PREFIX="$DEPS/opus-$NAME"

if [ ! -f "$PREFIX/lib/libopus.a" ]; then
  mkdir -p "$DEPS"
  TARBALL="$DEPS/opus-$VERSION.tar.gz"
  [ -f "$TARBALL" ] || curl -fsSL --proto '=https' -o "$TARBALL" "$URL" >&2
  if command -v sha256sum >/dev/null 2>&1; then
    echo "$SHA256  $TARBALL" | sha256sum -c - >&2
  else
    echo "$SHA256  $TARBALL" | shasum -a 256 -c - >&2
  fi
  WORK="$DEPS/work-$NAME"
  rm -rf "$WORK" && mkdir -p "$WORK"
  tar -xzf "$TARBALL" -C "$WORK"
  (
    cd "$WORK/opus-$VERSION"
    ./configure ${HOST:+--host="$HOST"} --prefix="$PREFIX" --disable-shared --enable-static \
      --with-pic --disable-doc --disable-extra-programs >"$WORK/configure.log" 2>&1
    make -j4 >"$WORK/make.log" 2>&1
    make install >"$WORK/install.log" 2>&1
  ) || { echo "libopus build failed; see $WORK/*.log" >&2; exit 1; }
  rm -rf "$WORK"
fi
echo "$PREFIX"
