#!/usr/bin/env bash
# Deploys the built module to a Move over SSH.
#   MOVE_HOST=ableton@192.168.x.y ./scripts/install.sh
#
# Quit Movestar first (Shift+Back): a loaded dsp.so stays loaded until then.
# Files are unpacked over the existing folder, so secrets/, config.json and
# state/ on the device survive.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
MOVE_HOST="${MOVE_HOST:-ableton@move.local}"
TOOLS=/data/UserData/schwung/modules/tools
TARBALL="$REPO_ROOT/dist/movestar-module.tar.gz"

"$REPO_ROOT/scripts/build.sh"

scp -o ConnectTimeout=8 "$TARBALL" "$MOVE_HOST:/data/UserData/movestar-module.tar.gz"
ssh -o ConnectTimeout=8 "$MOVE_HOST" "
  set -e
  test -d $TOOLS || { echo 'ERROR: $TOOLS not found. Is Schwung installed?' >&2; exit 1; }
  # Replace dsp.so by rename so a copy that is still loaded is never overwritten.
  rm -f $TOOLS/movestar/dsp.so
  tar -xzf /data/UserData/movestar-module.tar.gz -C $TOOLS/
  rm -f /data/UserData/movestar-module.tar.gz
  echo 'Installed to $TOOLS/movestar'
"
