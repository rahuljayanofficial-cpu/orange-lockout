#!/bin/sh
# Orange Lockout - M1 scenario. Runs on the QNX 8.0 target as root.
#   sh m1_scenario.sh <bindir> <logdir>
# Two technicians lock the car; three requesters keep asking to close the
# contactors; the lock service is killed twice while locks are on; wrong and
# forged unlocks are tried; the last lock comes off with a low, then a safe,
# insulation reading. Every line of every log is timestamped.
B=${1:-/data/hv/bin}
L=${2:-/data/hvlog}

rm -rf "$L" /data/hvlock
mkdir -p "$L"
S="$L/scenario.log"
note() { "$B/hvtech" note "$@" >> "$S"; }
tech() { "$B/hvtech" "$@" >> "$S" 2>&1; }
status() { note "status: $(cat /dev/hv/status)"; }

"$B/keeper" "$B" "$L" >> "$L/keeper.log" 2>&1 &
KEEPER=$!
i=0
while [ ! -e /dev/hv/lock ] && [ $i -lt 30 ]; do sleep 1; i=$((i + 1)); done
echo 650 > /dev/hv/insulation
note "start: asha and ben are about to work on the car"
status

tech lock asha 4821
tech lock ben 1937
status

note "the car wakes: battery manager, owner's app and scan tool start asking to close"
"$B/requester" bms 700 > "$L/bms.log" 2>&1 &
R1=$!
"$B/requester" app 900 > "$L/app.log" 2>&1 &
R2=$!
"$B/requester" scan 1100 > "$L/scan.log" 2>&1 &
R3=$!
sleep 6
status

note "crash 1: kill -9 the lock service (pid $(cat $L/lockd.pid)) with 2 locks on"
kill -9 "$(cat $L/lockd.pid)"
sleep 1
note "during the outage"
status
sleep 4
note "after the restart"
status
tech status

note "unlock attempts that must fail"
tech unlock asha 1937
tech unlock asha 0000
tech -u 3005 unlock asha 4821
note "ben removes his own lock"
tech unlock ben 1937
sleep 3

note "crash 2: kill -9 the lock service (pid $(cat $L/lockd.pid)) with 1 lock on"
kill -9 "$(cat $L/lockd.pid)"
sleep 5
note "after the restart"
status
tech status

note "insulation reading falls to 300"
echo 300 > /dev/hv/insulation
note "asha removes the last lock"
tech unlock asha 4821
sleep 5
status

note "insulation reading back to 650"
echo 650 > /dev/hv/insulation
sleep 4
status

note "end: stopping requesters and services"
kill "$R1" "$R2" "$R3"
kill "$KEEPER"
sleep 2
note "done"
