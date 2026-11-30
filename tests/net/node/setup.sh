#!/bin/sh
# Adapt the stock configuration for testing:
#  - the [allstar-public] dialplan stays as shipped, except that the call to the
#    AllStarLink token service is replaced by a comparison with a fixed token;
#  - nothing registers with or reports to the real network;
#  - a second hub, 1998, can be linked to 1999.
set -eu
cd /etc/asterisk
GOOD=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef

grep -q 'api.allstarlink.org/v1/appauth/validate' extensions.conf
sed -i "s#same => n,Set(RESP=\${CURL(https://api.allstarlink.org/v1/appauth/validate?t=\${TOKEN}&u=\${CALLSIGN})})#same => n,NoOp(login name \${CALLERID(name)} node \${CALLERID(num)})\n\tsame => n,Set(RESP=\${IF(\$[\"\${TOKEN}\" = \"$GOOD\"]?OHYES\${TOUPPER(\${CALLSIGN})}:?)})#" extensions.conf
! grep -v '^[[:space:]]*;' extensions.conf | grep -q 'api.allstarlink.org'

cat > iax.conf <<'IAX'
[general]
bindport = 4569
disallow = all
allow = ulaw
allow = adpcm
allow = gsm
jitterbuffer = yes
forcejitterbuffer = yes
dropcount = 2
maxjitterbuffer = 1000
maxjitterinterps = 10
resyncthreshold = 500
maxexcessbuffer = 80
minexcessbuffer = 10
jittershrinkrate = 1
autokill = yes
delayreject = yes

; for the link between the two local nodes
[radio]
type = user
context = radio-secure
auth = md5
disallow = all
allow = ulaw
requirecalltoken = no

; as shipped by AllStarLink
[allstar-public]
type = user
context = allstar-public
auth = md5
secret = allstar
disallow = all
requirecalltoken = no
allow = ulaw
allow = adpcm
allow = gsm
allow = g722
allow = slin16
IAX

sed -i 's/^require = res_rpt_http_registrations.so/noload = res_rpt_http_registrations.so/; s/^load\( *\)= chan_simpleusb.so/noload = chan_simpleusb.so/; s/^load\( *\)= chan_usbradio.so/noload = chan_usbradio.so/' modules.conf
printf '\n[modules](+)\nload = app_mixmonitor.so\n' >> modules.conf
# a node offering wideband codecs needs these, which the stock list leaves out
sed -i -E 's/^(no)?load([[:space:]]*)=([[:space:]]*)(codec_g722|codec_resample)\.so/load\2=\3\4.so/' modules.conf
for m in codec_g722 codec_resample; do
  grep -q -E "^load[[:space:]]*=[[:space:]]*$m\.so" modules.conf || printf 'load = %s.so\n' $m >> modules.conf
done
sed -i 's/^\(statpost_url\)/;\1/' rpt.conf

# no radio hardware: node 1999 becomes a hub
sed -i 's#^\([[:space:]]*rxchannel[[:space:]]*=[[:space:]]*\)SimpleUSB/1999#\1Local/pseudo#' rpt.conf
! grep -v '^[[:space:]]*;' rpt.conf | grep -q 'rxchannel[[:space:]]*=[[:space:]]*SimpleUSB'

# a second hub, found through rpt.conf rather than DNS
sed -i 's/^node_lookup_method = dns/node_lookup_method = file/' rpt.conf
sed -i 's#^1999 = radio@127.0.0.1/1999,NONE#&\n1998 = radio@127.0.0.1/1998,NONE#' rpt.conf
printf '\n[1998](node-main)\nrxchannel = Local/pseudo\n' >> rpt.conf
grep -q '^1998 = radio@' rpt.conf
