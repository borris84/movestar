#!/usr/bin/env bash
# Read-only checks of the Move before installing. Changes nothing on the device.
#   MOVE_HOST=ableton@192.168.x.y ./scripts/probe.sh
set -euo pipefail
MOVE_HOST="${MOVE_HOST:-ableton@move.local}"

ssh -o ConnectTimeout=8 "$MOVE_HOST" 'sh -s' <<'REMOTE'
S=/data/UserData/schwung
echo "== system";   uname -m -r; nproc
echo "== glibc (module needs 2.34 or newer)"; ldd --version 2>&1 | head -n 1
ls /lib/libc.so.6 /usr/lib/libc.so.6 2>/dev/null
echo "== schwung";  cat $S/host/version.txt $S/version.txt 2>/dev/null
ls -d $S $S/modules/tools $S/shared
echo "== shared UI files"
for f in constants input_filter screen_reader menu_layout; do ls $S/shared/$f.mjs; done
echo "== background support in this Schwung (want both counts above 0)"
for w in overtakeParked suspend_self_managed; do
  printf '%s: ' $w; grep -rl "$w" $S/shadow 2>/dev/null | wc -l
done
echo "== curl"; $S/bin/curl --version
echo "== certificate check, good bundle needs install first; empty bundle must FAIL"
$S/bin/curl -q -sS --cacert /dev/null -o /dev/null -w 'http %{http_code}\n' \
  https://api.allstarlink.org/ ; echo "curl exit $? (nonzero is correct here)"
echo "== system certificates"; ls -l /etc/ssl/certs/ca-certificates.crt 2>/dev/null || echo none
echo "== resolver"; cat /etc/resolv.conf
echo "== user library"; ls /data/UserData/UserLibrary /data/UserData/UserLibrary/Samples 2>/dev/null | head -n 20
echo "== space"; df -h /data
REMOTE
