#!/usr/bin/env bash
# Host tests, with AddressSanitizer and UBSan.
#   ./scripts/test.sh           native (macOS or Linux)
#   ./scripts/test.sh --linux   inside Docker, to exercise the Linux code paths
#
# These do NOT prove anything about on-device behaviour: audio, jack detection,
# background operation, speech, DNS or TLS on the Move. See docs/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"

if [ "${1:-}" = "--linux" ]; then
  docker build -q -t movestar-builder -f "$SCRIPT_DIR/Dockerfile" "$SCRIPT_DIR" >/dev/null
  docker run --rm -v "$REPO_ROOT:/build" -u "$(id -u):$(id -g)" -w /build \
    -e CC=gcc -e OUT=build/test-linux movestar-builder ./scripts/test.sh
  exit 0
fi

cd "$REPO_ROOT"
CC="${CC:-cc}"
OUT="${OUT:-build/test}"
mkdir -p "$OUT"
FLAGS=(-std=gnu11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined
       -fno-sanitize-recover=all -Isrc/dsp -pthread)

run() {
  local name="$1"; shift
  echo "=== $name ==="
  "$CC" "${FLAGS[@]}" "tests/host/$name.c" "$@" -o "$OUT/$name" -lm -lresolv
  "$OUT/$name"
}

DSP=src/dsp
run test_levels  $DSP/levels.c
run test_spawn   $DSP/childproc.c
run test_appauth $DSP/appauth.c $DSP/json.c $DSP/childproc.c
run test_resolve $DSP/resolve.c
run test_codec   $DSP/md5.c $DSP/ulaw.c
run test_audio   $DSP/resample.c $DSP/limiter.c
run test_jitter  $DSP/jitter.c $DSP/ulaw.c
run test_ptt     $DSP/ptt.c
run test_iax2    $DSP/iax2.c $DSP/md5.c
run test_plugin  $DSP/plugin.c $DSP/engine.c $DSP/ptt.c $DSP/iax2.c $DSP/md5.c \
                 $DSP/ulaw.c $DSP/jitter.c $DSP/limiter.c $DSP/resample.c $DSP/resolve.c \
                 tests/host/fake_dialer.c
if command -v node >/dev/null 2>&1; then
  echo "=== test_ui ==="
  node tests/ui/test_ui.mjs
else
  echo "=== test_ui SKIPPED (no node) ==="
fi
echo "All host tests passed."
