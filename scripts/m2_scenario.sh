#!/bin/sh
# Orange Lockout - M2 fault run. Runs on the QNX 8.0 target as root.
#   sh m2_scenario.sh <bindir> <logdir>
# Two technicians lock the car through the tablet page's service. The car's
# own wake-ups (12 V top-up, cabin warming on a timer), the owner's app and a
# scan tool keep asking to close the contactors. The lock service is killed
# twice and the contactor driver once while locks are on. Three wrong PINs
# start a pause on one lock. The last lock comes off with a low, then a safe,
# insulation reading. "SHOT <name>" on stdout marks a moment worth a picture
# of the page; the run waits there for a few seconds.
B=${1:-/data/hv/bin}
L=${2:-/data/hvlog}

rm -rf "$L" /data/hvlock
mkdir -p "$L"
S="$L/scenario.log"
note() { "$B/hvtech" note "$@" >> "$S"; }
tech() { "$B/hvtech" "$@" >> "$S" 2>&1; }
web() { "$B/tablet" post "$@" >> "$S" 2>&1; }   # the same calls the page's buttons make
status() { note "status: $(cat /dev/hv/status)"; }
shot() {
    "$B/tablet" get /api/state > "$L/state-$1.json" 2>/dev/null
    note "page snapshot: $1"
    echo "SHOT $1"
    sleep 12
}

"$B/keeper" "$B" "$L" >> "$L/keeper.log" 2>&1 &
KEEPER=$!
i=0
until "$B/tablet" get /api/state > /dev/null 2>&1 || [ $i -ge 40 ]; do sleep 1; i=$((i + 1)); done
echo 650 > /dev/hv/insulation
note "start: asha and ben are about to work on the car"
status

note "asha and ben place their locks from the tablet page"
web /api/lock "name=asha&pin=4821"
web /api/lock "name=ben&pin=1937"
status

note "the car wakes: 12 V top-up and cabin warming on a timer; the owner's app and a scan tool ask too"
"$B/requester" bms 700 > "$L/bms.log" 2>&1 &
R1=$!
"$B/requester" climate 1300 > "$L/climate.log" 2>&1 &
R2=$!
"$B/requester" app 900 > "$L/app.log" 2>&1 &
R3=$!
"$B/requester" scan 1100 > "$L/scan.log" 2>&1 &
R4=$!
sleep 6
status
shot locked

note "fault 1: kill -9 the lock service (pid $(cat $L/lockd.pid)) with 2 locks on"
kill -9 "$(cat $L/lockd.pid)"
sleep 4
note "after the lock service restart"
status
tech status

note "fault 2: kill -9 the contactor driver (pid $(cat $L/contactor.pid)) with 2 locks on"
kill -9 "$(cat $L/contactor.pid)"
sleep 4
note "after the contactor driver restart"
status
tech status

note "three wrong PINs for asha's lock from the tablet page"
web /api/unlock "name=asha&pin=1937"
web /api/unlock "name=asha&pin=0000"
web /api/unlock "name=asha&pin=1111"
note "asha's right PIN during the pause"
web /api/unlock "name=asha&pin=4821"
note "the scan tool's user sends asha's unlock straight to the lock service"
tech -u 3005 unlock asha 4821
shot pin-pause

note "ben removes his own lock"
web /api/unlock "name=ben&pin=1937"

note "fault 3: kill -9 the lock service (pid $(cat $L/lockd.pid)) with 1 lock on, during the PIN pause"
kill -9 "$(cat $L/lockd.pid)"
sleep 4
note "after the lock service restart"
status
tech status
note "asha's right PIN again, still during the pause"
web /api/unlock "name=asha&pin=4821"

note "insulation reading falls to 300"
echo 300 > /dev/hv/insulation
note "waiting for the PIN pause to end"
sleep 15
note "asha removes the last lock"
i=0
until web /api/unlock "name=asha&pin=4821" || [ $i -ge 10 ]; do sleep 3; i=$((i + 1)); done
sleep 5
status
shot insulation-low

note "insulation reading back to 650"
echo 650 > /dev/hv/insulation
sleep 4
status
shot power-on

note "end: stopping requesters and services"
kill "$R1" "$R2" "$R3" "$R4"
kill "$KEEPER"
sleep 2
note "done"
