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

# Third-party code is built once, without warnings or sanitizers.
OPUS="$("$SCRIPT_DIR/deps.sh")"
RNNOISE="$("$SCRIPT_DIR/deps.sh" "" rnnoise)"
mkdir -p "$OUT/third_party"
for f in third_party/gsm/src/*.c; do
  "$CC" -O2 -w -DSASR -DNeedFunctionPrototypes=1 -Ithird_party/gsm/inc -c "$f" \
    -o "$OUT/third_party/gsm_$(basename "$f" .c).o"
done
for f in third_party/g722/*.c; do
  "$CC" -O2 -w -Ithird_party/g722 -c "$f" -o "$OUT/third_party/$(basename "$f" .c).o"
done
FLAGS+=(-isystem third_party/g722 -isystem third_party/gsm/inc -isystem "$OPUS/include/opus"
        -isystem "$RNNOISE/include")
CODEC=($DSP/codec.c $DSP/adpcm.c $DSP/ulaw.c "$OUT"/third_party/*.o "$OPUS/lib/libopus.a")

run test_levels  $DSP/levels.c
run test_spawn   $DSP/childproc.c
run test_appauth $DSP/appauth.c $DSP/secret.c $DSP/json.c $DSP/childproc.c
run test_secret  $DSP/secret.c $DSP/appauth.c $DSP/json.c $DSP/childproc.c
run test_resolve $DSP/resolve.c
run test_codec   $DSP/md5.c $DSP/ulaw.c
run test_codecs  "${CODEC[@]}" $DSP/limiter.c $DSP/resample.c
run test_board
run test_chain   $DSP/chain.c $DSP/limiter.c "$RNNOISE/lib/librnnoise.a"
run test_choice  $DSP/choice.c "${CODEC[@]}"
run test_recorder $DSP/recorder.c $DSP/resample.c
run test_store   $DSP/store.c $DSP/secret.c $DSP/appauth.c $DSP/json.c $DSP/childproc.c $DSP/resolve.c
run test_audio   $DSP/resample.c $DSP/limiter.c
run test_jitter  $DSP/jitter.c
run test_ptt     $DSP/ptt.c $DSP/cue.c
run test_iax2    $DSP/iax2.c $DSP/md5.c
run test_plugin  $DSP/chain.c $DSP/levels.c $DSP/recorder.c "$RNNOISE/lib/librnnoise.a" $DSP/plugin.c $DSP/engine.c $DSP/ptt.c $DSP/cue.c $DSP/iax2.c $DSP/md5.c \
                 $DSP/jitter.c $DSP/limiter.c $DSP/resample.c $DSP/resolve.c $DSP/choice.c \
                 $DSP/store.c $DSP/secret.c $DSP/appauth.c $DSP/json.c $DSP/childproc.c \
                 "${CODEC[@]}" tests/host/fake_dialer.c
if command -v node >/dev/null 2>&1; then
  echo "=== test_ui ==="
  node tests/ui/test_ui.mjs
  echo "=== test_web ==="
  node tests/web/test_web.mjs
else
  echo "=== test_ui and test_web SKIPPED (no node) ==="
fi
echo "All host tests passed."
