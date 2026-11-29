#!/usr/bin/env bash
# Cross-compiles the ARM64 dsp.so and packages dist/movestar-module.tar.gz.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
IMAGE_NAME="movestar-builder"

if [ ! -f "/.dockerenv" ]; then
  command -v docker >/dev/null 2>&1 || { echo "ERROR: Docker is required." >&2; exit 1; }
  docker build -q -t "$IMAGE_NAME" -f "$SCRIPT_DIR/Dockerfile" "$SCRIPT_DIR" >/dev/null
  docker run --rm -v "$REPO_ROOT:/build" -u "$(id -u):$(id -g)" -w /build \
    "$IMAGE_NAME" ./scripts/build.sh
  exit 0
fi

CROSS_PREFIX="${CROSS_PREFIX:-aarch64-linux-gnu-}"
cd "$REPO_ROOT"
OUT=dist/movestar
rm -rf "$OUT" dist/movestar-module.tar.gz
mkdir -p "$OUT/certs"

echo "Compiling dsp.so..."
"${CROSS_PREFIX}gcc" -std=gnu11 -O3 -g -Wall -Wextra -Werror -shared -fPIC \
  -Wl,--no-undefined \
  src/dsp/plugin.c src/dsp/engine.c src/dsp/dialer.c src/dsp/ptt.c src/dsp/iax2.c \
  src/dsp/md5.c src/dsp/ulaw.c src/dsp/jitter.c src/dsp/limiter.c src/dsp/resample.c \
  src/dsp/appauth.c src/dsp/childproc.c src/dsp/json.c src/dsp/resolve.c \
  -Isrc/dsp -o "$OUT/dsp.so" -lpthread -lm -lresolv

cp src/module.json src/settings-schema.json src/help.json src/ui.js "$OUT/"
# Root certificates for verifying api.allstarlink.org.
cp /etc/ssl/certs/ca-certificates.crt "$OUT/certs/cacert.pem"
chmod +x "$OUT/dsp.so"

tar -C dist -czf dist/movestar-module.tar.gz movestar

echo "Shared libraries needed:"
"${CROSS_PREFIX}readelf" -d "$OUT/dsp.so" | awk '/NEEDED/ {print "  " $NF}'
echo "Newest glibc symbol version required:"
"${CROSS_PREFIX}objdump" -T "$OUT/dsp.so" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1 | sed 's/^/  /'
echo "Built dist/movestar-module.tar.gz"
