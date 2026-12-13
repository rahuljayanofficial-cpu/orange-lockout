#!/bin/sh
# Orange Lockout - the run behind the demo video. Runs on the QNX 8.0 target as root.
#   sh film_scenario.sh <bindir> <logdir>
# The car's four requesters ask for power at a calm pace while a browser uses
# the tablet page: Asha places her lock, Ben's PIN is tried on it, and Asha
# removes it at the end. This script does what no page can do: after the
# refused PIN it kills the lock service with Asha's lock on, then lowers the
# insulation reading; once the last lock is off it waits, then raises the
# reading to a safe value. "SHOT film" on stdout is the moment to start filming.
B=${1:-/data/hv/bin}
L=${2:-/data/hvlog}

rm -rf "$L" /data/hvlock
mkdir -p "$L"
S="$L/scenario.log"
note() { "$B/hvtech" note "$@" >> "$S"; }
state() { "$B/tablet" get /api/state 2>/dev/null; }
up() { state > /dev/null; }
has_lock() { state | grep -q "\"tech\":\"$1\""; }
no_locks() {
    case "$(state)" in *'"lockService":true'*'"locks":[]'*) return 0 ;; esac
    return 1
}
pin_refused() { grep -q "reason=pin-mismatch" "$L/lockd.log"; }
wait_for() {   # wait_for <seconds> <test...>
    m=$1; shift; i=0
    until "$@" || [ $i -ge "$m" ]; do sleep 1; i=$((i + 1)); done
}

"$B/keeper" "$B" "$L" >> "$L/keeper.log" 2>&1 &
KEEPER=$!
wait_for 40 up
echo 650 > /dev/hv/insulation
note "film: the car's four requesters ask for power at a calm pace"
"$B/requester" bms 2300 > "$L/bms.log" 2>&1 &
R1=$!
"$B/requester" climate 3700 > "$L/climate.log" 2>&1 &
R2=$!
"$B/requester" app 2900 > "$L/app.log" 2>&1 &
R3=$!
"$B/requester" scan 4100 > "$L/scan.log" 2>&1 &
R4=$!
sleep 3
echo "SHOT film"

wait_for 300 has_lock asha
note "asha's lock is on"
wait_for 300 pin_refused
note "a wrong PIN was refused on asha's lock"
sleep 4
note "fault: kill -9 the lock service (pid $(cat $L/lockd.pid)) with asha's lock on"
kill -9 "$(cat $L/lockd.pid)"
sleep 6
note "insulation reading falls to 300"
echo 300 > /dev/hv/insulation
wait_for 300 no_locks
note "the last lock is off"
sleep 7
note "insulation reading back to 650"
echo 650 > /dev/hv/insulation
sleep 30

note "end: stopping requesters and services"
kill "$R1" "$R2" "$R3" "$R4"
kill "$KEEPER"
sleep 2
note "done"
