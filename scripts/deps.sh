#!/usr/bin/env bash
# Fetches a library (checksum pinned) and builds it as a static library.
#   ./scripts/deps.sh [host-triple] [opus|rnnoise]
# The triple is e.g. aarch64-linux-gnu; empty means native. Default: opus.
# Prints the install prefix. Everything lands under build/deps/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
HOST="${1:-}"
LIB="${2:-opus}"
case "$LIB" in
  opus)
    VERSION=1.5.2
    SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
    URL="https://downloads.xiph.org/releases/opus/opus-$VERSION.tar.gz" ;;
  rnnoise)
    VERSION=0.2 # the release tarball includes the trained model
    SHA256=90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37
    URL="https://github.com/xiph/rnnoise/releases/download/v$VERSION/rnnoise-$VERSION.tar.gz" ;;
  *) echo "unknown library: $LIB" >&2; exit 1 ;;
esac
NAME="${HOST:-native-$(uname -s)-$(uname -m)}"
DEPS="$REPO_ROOT/build/deps"
PREFIX="$DEPS/$LIB-$NAME"

fetch() {
  mkdir -p "$DEPS"
  TARBALL="$DEPS/$LIB-$VERSION.tar.gz"
  [ -f "$TARBALL" ] || curl -fsSL --proto '=https' -o "$TARBALL" "$URL" >&2
  if command -v sha256sum >/dev/null 2>&1; then
    echo "$SHA256  $TARBALL" | sha256sum -c - >&2
  else
    echo "$SHA256  $TARBALL" | shasum -a 256 -c - >&2
  fi
  WORK="$DEPS/work-$LIB-$NAME"
  rm -rf "$WORK" && mkdir -p "$WORK"
  tar -xzf "$TARBALL" -C "$WORK"
}

if [ ! -f "$PREFIX/lib/lib$LIB.a" ] && [ "$LIB" = rnnoise ]; then
  fetch
  CC="${HOST:+$HOST-}gcc"
  [ -n "$HOST" ] || CC="${CC:-cc}"
  command -v "$CC" >/dev/null 2>&1 || CC=cc
  SRC="$WORK/rnnoise-$VERSION"
  mkdir -p "$WORK/obj" "$PREFIX/lib" "$PREFIX/include"
  # The portable and NEON paths; the x86 run-time dispatch is not built.
  for f in denoise rnn pitch kiss_fft celt_lpc nnet nnet_default parse_lpcnet_weights \
    rnnoise_data rnnoise_tables; do
    "$CC" -O3 -fPIC -w -I"$SRC/include" -I"$SRC/src" -I"$REPO_ROOT/third_party/rnnoise" \
      -c "$SRC/src/$f.c" -o "$WORK/obj/$f.o"
  done
  "${HOST:+$HOST-}ar" rcs "$PREFIX/lib/librnnoise.a" "$WORK/obj"/*.o
  cp "$SRC/include/rnnoise.h" "$PREFIX/include/"
  cp "$SRC/COPYING" "$PREFIX/"
  rm -rf "$WORK"
fi

if [ "$LIB" = opus ] && { [ ! -f "$PREFIX/lib/libopus.a" ] || [ ! -f "$PREFIX/COPYING" ]; }; then
  fetch
  (
    cd "$WORK/opus-$VERSION"
    ./configure ${HOST:+--host="$HOST"} --prefix="$PREFIX" --disable-shared --enable-static \
      --with-pic --disable-doc --disable-extra-programs >"$WORK/configure.log" 2>&1
    make -j4 >"$WORK/make.log" 2>&1
    make install >"$WORK/install.log" 2>&1
    cp COPYING "$PREFIX/"
  ) || { echo "libopus build failed; see $WORK/*.log" >&2; exit 1; }
  rm -rf "$WORK"
fi
echo "$PREFIX"
