#!/bin/sh
# Orange Lockout - start everything and leave it running so the tablet page
# can be used. Runs on the QNX 8.0 target as root.
#   sh page_demo.sh <bindir> <logdir> [seconds, default 60]
# The car's four requesters keep asking to close the contactors. Open the page
# (guest port 8080), place a lock and watch them being refused. Prints
# "SHOT page" once the page is up.
B=${1:-/data/hv/bin}
L=${2:-/data/hvlog}
T=${3:-60}

rm -rf "$L" /data/hvlock
mkdir -p "$L"
S="$L/scenario.log"
note() { "$B/hvtech" note "$@" >> "$S"; }

"$B/keeper" "$B" "$L" >> "$L/keeper.log" 2>&1 &
KEEPER=$!
i=0
until "$B/tablet" get /api/state > /dev/null 2>&1 || [ $i -ge 40 ]; do sleep 1; i=$((i + 1)); done
echo 650 > /dev/hv/insulation
note "page demo: services and the car's requesters running for $T s"
"$B/requester" bms 700 > "$L/bms.log" 2>&1 &
R1=$!
"$B/requester" climate 1300 > "$L/climate.log" 2>&1 &
R2=$!
"$B/requester" app 900 > "$L/app.log" 2>&1 &
R3=$!
"$B/requester" scan 1100 > "$L/scan.log" 2>&1 &
R4=$!
sleep 2
echo "SHOT page"
sleep "$T"

note "end: stopping requesters and services"
kill "$R1" "$R2" "$R3" "$R4"
kill "$KEEPER"
sleep 2
note "done"
