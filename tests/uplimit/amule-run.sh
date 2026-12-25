#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# [limit-616] uploads of the test (tst_uplimit realClients) to real aMule 2.3.3 daemons, all in a private user and
# network namespace that reaches no other computer: a dummy interface with TEST-NET-2 addresses (198.51.100.0/24,
# never routed; aMule refuses LAN and loopback sources), the uploader at .1, aMule n at .(1+n), a minimal eD2k
# server (amule_fake_server.py) at .200 so that aMule counts as connected and asks for sources.
# aMule from Ubuntu's packages unpacked (no install): AMULE_ROOT=<dir with usr/bin/amuled>, see build/interop/README.md.
# usage: amule-run.sh <work dir> <aMules 1..8> <BitTorrent leechers> <obfuscation on|off> <compressible 0|1> [seconds]
# Not run by ctest.
set -u
unset DISPLAY XAUTHORITY
W=$1 N=$2 BT=$3 OBF=$4 COMP=$5 SECS=${6:-60}
HERE=$(cd "$(dirname "$0")" && pwd)
B=${BUILD_DIR:-$HERE/../../build/linux}
R=${AMULE_ROOT:?AMULE_ROOT}
TEMPLATE=${AMULE_CONF:?AMULE_CONF: an amule.conf written by aMule 2.3.3 (every key present)}
mkdir -p "$W"
export W N BT OBF COMP SECS HERE B R TEMPLATE NETEM=${NETEM:-} KBS=${KBS:-300} SAME_HASH=${SAME_HASH:-0}
exec unshare -rn bash -c '
set -u
ip link set lo up; ip link add d0 type dummy; ip link set d0 up
for a in $(seq 1 $((N + 1))) 200; do ip addr add 198.51.100.$a/24 dev d0; done
# a line of the real world on every packet of this network (they all go over lo): NETEM="delay 40ms" and the like
[ -n "${NETEM:-}" ] && tc qdisc add dev lo root netem $NETEM limit 100000
export LD_LIBRARY_PATH=$R/usr/lib/x86_64-linux-gnu
CRYPT=0; [ "$OBF" = on ] && CRYPT=3
rm -f $W/spec.txt
python3 -I $HERE/amule_fake_server.py 198.51.100.200 4661 $W/spec.txt 198.51.100.1 $CRYPT > $W/server.out 2>&1 &
SRV=$!
PIDS=""
for i in $(seq 1 $N); do
  H=$W/home$i; rm -rf $H; mkdir -p $H/.aMule/Temp $H/.aMule/Incoming $H/.run
  sed -e "s|^Nick=.*|Nick=limit-amule-$i|" -e "s|^Address=.*|Address=198.51.100.$((1 + i))|" -e "s|^ECPort=.*|ECPort=$((4711 + i))|" \
      -e "s|^TempDir=.*|TempDir=$H/.aMule/Temp|" -e "s|^IncomingDir=.*|IncomingDir=$H/.aMule/Incoming|" \
      -e "s|^MaxUpload=.*|MaxUpload=0|" -e "s|^MaxDownload=.*|MaxDownload=0|" -e "s|^ConnectToKad=.*|ConnectToKad=0|" \
      -e "s|^Autoconnect=.*|Autoconnect=0|" -e "s|^Reconnect=.*|Reconnect=0|" -e "s|^Serverlist=.*|Serverlist=0|" \
      -e "s|^IsClientCryptLayerSupported=.*|IsClientCryptLayerSupported=$([ $OBF = on ] && echo 1 || echo 0)|" \
      -e "s|^IsCryptLayerRequested=.*|IsCryptLayerRequested=$([ $OBF = on ] && echo 1 || echo 0)|" \
      -e "s|^IsClientCryptLayerRequired=.*|IsClientCryptLayerRequired=0|" "$TEMPLATE" > $H/.aMule/amule.conf
  : > $H/.aMule/ipfilter.dat; : > $H/.aMule/ipfilter_static.dat
  # [limit-616] r2b a user hash of its own (preferences.dat: version 0x14, then the hash). aMule makes one at its first
  # start from rand() seeded with the millisecond (Preferences.cpp): daemons started in the same millisecond had the
  # same hash, and every eD2k client (ours too, eMule, aMule) takes one hash for one client: one upload, the others
  # queued behind it. SAME_HASH=1 gives all of them one hash (that case, on purpose)
  if [ "${SAME_HASH:-0}" = 1 ]; then printf "\x14\x63\x13\xf9\x2f\xfd\x1e\xe3\x0f\xb4\x21\x9e\x51\x3e\x84\xab\xc5" > $H/.aMule/preferences.dat
  else { printf "\x14"; head -c 16 /dev/urandom; } > $H/.aMule/preferences.dat; fi
  HOME=$H XDG_RUNTIME_DIR=$H/.run $R/usr/bin/amuled -c $H/.aMule --log-stdout > $W/amuled$i.out 2>&1 &
  PIDS="$PIDS $!"
done
amc() { HOME=$W/home$1 $R/usr/bin/amulecmd -h 127.0.0.1 -p $((4711 + $1)) -P interop -c "$2" 2>&1 | grep ">" ; }
sleep 4
for i in $(seq 1 $N); do amc $i "add ed2k://|server|198.51.100.200|4661|/"; amc $i "connect 198.51.100.200:4661"; done
J=$(ctest --test-dir $B --show-only=json-v1 2>/dev/null)
WD=$(printf "%s" "$J" | python3 -c "import json,sys;d=json.load(sys.stdin);t=[x for x in d[\"tests\"] if x[\"name\"]==\"uplimit\"][0];print([p[\"value\"] for p in t[\"properties\"] if p[\"name\"]==\"WORKING_DIRECTORY\"][0])")
( cd $WD && exec env QT_QPA_PLATFORM=offscreen MX_LOOPBACK_ONLY=0 MX_UPLIMIT_AMULE=$N MX_UPLIMIT_BT=$BT MX_UPLIMIT_MS=$((SECS * 1000)) \
    MX_UPLIMIT_AMULE_SPEC=$W/spec.txt MX_UPLIMIT_ED2K_BIND=198.51.100.1 MX_UPLIMIT_ED2K_OBFUSCATION=$([ $OBF = on ] && echo 1 || echo 0) \
    $([ $COMP = 1 ] && echo MX_UPLIMIT_COMPRESSIBLE=1) MX_UPLIMIT_KBS=${KBS:-300} ${UPLIMIT_EXTRA_ENV:-} \
    setpriv --bounding-set=-all --inh-caps=-all nice -n 10 $B/bin/tst_uplimit realClients ) > $W/test.out 2>&1 &
T=$!
# [limit-616] r2b the TCP connections to the uploader, every half second (who dialled it, in which state)
( while kill -0 $T 2>/dev/null; do echo "T $(date +%s.%N | cut -c1-14)"; ss -tanH | grep -F "198.51.100.1:" ; sleep 0.5; done ) > $W/ss.txt 2>&1 &
for k in $(seq 1 120); do [ -s $W/spec.txt ] && break; sleep 1; done
echo "links added at $(date +%s.%N | cut -c1-14)" > $W/times.txt
read H SZ P U < $W/spec.txt
for i in $(seq 1 $N); do
  if [ "$OBF" = on ]; then amc $i "add ed2k://|file|limit test file.bin|$SZ|$H|/"
  else amc $i "add ed2k://|file|limit test file.bin|$SZ|$H|/|sources,198.51.100.1:$P|/"; fi
done
wait $T
echo "test exit $?" >> $W/test.out
for i in $(seq 1 $N); do amc $i "show dl" > $W/amule$i-dl.txt; amc $i shutdown > /dev/null; done
sleep 3
kill $SRV $PIDS 2>/dev/null
wait
'
