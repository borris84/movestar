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

OPUS="$("$SCRIPT_DIR/deps.sh" "${CROSS_PREFIX%-}")"
RNNOISE="$("$SCRIPT_DIR/deps.sh" "${CROSS_PREFIX%-}" rnnoise)"
OBJ=build/obj-arm64
rm -rf "$OBJ" && mkdir -p "$OBJ"

echo "Compiling third-party codecs..."
for f in third_party/gsm/src/*.c; do
  "${CROSS_PREFIX}gcc" -O3 -fPIC -w -DSASR -DNeedFunctionPrototypes=1 -Ithird_party/gsm/inc \
    -c "$f" -o "$OBJ/gsm_$(basename "$f" .c).o"
done
for f in third_party/g722/*.c; do
  "${CROSS_PREFIX}gcc" -O3 -fPIC -w -Ithird_party/g722 -c "$f" -o "$OBJ/$(basename "$f" .c).o"
done

echo "Compiling dsp.so..."
# Only the plugin entry point is exported, so that the codec libraries cannot
# collide with symbols in the host process.
printf '{ global: move_plugin_init_v2; local: *; };\n' > "$OBJ/exports.map"
"${CROSS_PREFIX}gcc" -std=gnu11 -O3 -g -Wall -Wextra -Werror -shared -fPIC \
  -Wl,--no-undefined -Wl,--version-script="$OBJ/exports.map" -Wl,-Bsymbolic \
  src/dsp/plugin.c src/dsp/engine.c src/dsp/dialer.c src/dsp/ptt.c src/dsp/cue.c \
  src/dsp/iax2.c src/dsp/md5.c src/dsp/ulaw.c src/dsp/jitter.c src/dsp/limiter.c \
  src/dsp/resample.c src/dsp/codec.c src/dsp/adpcm.c src/dsp/choice.c \
  src/dsp/appauth.c src/dsp/childproc.c src/dsp/json.c src/dsp/resolve.c src/dsp/store.c \
  src/dsp/chain.c src/dsp/levels.c src/dsp/recorder.c src/dsp/secret.c \
  "$OBJ"/*.o "$OPUS/lib/libopus.a" "$RNNOISE/lib/librnnoise.a" \
  -Isrc/dsp -isystem third_party/g722 -isystem third_party/gsm/inc \
  -isystem "$OPUS/include/opus" -isystem "$RNNOISE/include" \
  -o "$OUT/dsp.so" -lpthread -lm -lresolv

mkdir -p "$OUT/licenses"
cp LICENSE THIRD_PARTY_LICENSES.md third_party/gsm/COPYRIGHT "$OUT/licenses/"
cp "$RNNOISE/COPYING" "$OUT/licenses/COPYING.rnnoise"
cp "$OPUS/COPYING" "$OUT/licenses/COPYING.opus"
cp src/module.json src/settings-schema.json src/help.json "$OUT/"
# One file: see src/ui/10-core.js.
cat src/ui/*.js > "$OUT/ui.js"
"$SCRIPT_DIR/web.sh" "$OUT/web_ui.html"
# Root certificates for verifying api.allstarlink.org.
cp /etc/ssl/certs/ca-certificates.crt "$OUT/certs/cacert.pem"
chmod +x "$OUT/dsp.so"

tar -C dist -czf dist/movestar-module.tar.gz movestar

echo "Shared libraries needed:"
"${CROSS_PREFIX}readelf" -d "$OUT/dsp.so" | awk '/NEEDED/ {print "  " $NF}'
echo "Newest glibc symbol version required:"
"${CROSS_PREFIX}objdump" -T "$OUT/dsp.so" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1 | sed 's/^/  /'
echo "Built dist/movestar-module.tar.gz"
