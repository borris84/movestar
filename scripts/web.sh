#!/usr/bin/env bash
# Writes web_ui.html: the page, with the text formats it shares with the
# on-device screen put in.
set -euo pipefail

REPO_ROOT="$(dirname "$(cd "$(dirname "$0")" && pwd)")"
PAGE="$REPO_ROOT/src/web/page.html"
awk -v shared="$REPO_ROOT/src/ui/20-directory.js $REPO_ROOT/src/ui/25-shared.js" '
  $0 == "/*@@SHARED@@*/" {
    n = split(shared, file, " ")
    for (i = 1; i <= n; i++) while ((getline line < file[i]) > 0) print line
    found = 1
    next
  }
  { print }
  END { if (!found) exit 1 }
' "$PAGE" > "$1"
