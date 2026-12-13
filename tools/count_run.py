#!/usr/bin/env python3
"""Count what happened in one Orange Lockout run, from its logs alone.

    python tools/count_run.py <logdir>

Reads the logs a run wrote on the QNX target (lockd, contactor, keeper,
tablet, the requesters and the scenario), merges them by timestamp, and
prints the counts. Exit status 1 if any rule was broken:
  - a close request granted while a lock was on
  - the contactors closing while a lock was on, or below the insulation minimum
  - a crash with locks on that did not leave the contactors open or lost a lock
  - an unlock let through during a PIN pause
  - the scan tool opening the contactor driver directly
"""
import os
import re
import sys

LINE = re.compile(r"^(\d+\.\d+) (\S+) EV=(\S+)(.*)$")
PAIR = re.compile(r'(\w+)=("([^"]*)"|\S+)')
INSULATION_MIN = 500
PIN_PAUSE_S = 30


def events(path):
    out = []
    if not os.path.exists(path):
        return out
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            m = LINE.match(raw.strip())
            if not m:
                continue
            kv = {k: (q if q != "" or v.startswith('"') else v) for k, v, q in PAIR.findall(m.group(4))}
            out.append((float(m.group(1)), m.group(2), m.group(3), kv))
    return out


def how(crash):
    return "kill -9" if crash.get("signal") == "9" else "died, signal %s" % crash.get("signal")


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "."
    ev = []
    for name in ("lockd", "contactor", "keeper", "tablet", "bms", "climate", "app", "scan", "scenario"):
        ev += events(os.path.join(d, name + ".log"))
    ev.sort(key=lambda e: e[0])
    broken = []

    # Lock count over time, from the lock service's own log.
    locks = 0
    close_locked = close_locked_refused = 0
    by_from = {}
    closed_while_locked = 0
    closes = []
    unlock_ok = 0
    unlock_refused = {}
    pause_until = {}
    ccrashes = []  # contactor driver crashes
    http = {}
    no_answer = 0
    direct = direct_refused = 0
    cmd_refused = 0
    crashes = []
    insulation_refused = granted_after = 0
    last_unlock_t = None
    already = 0
    lost = []  # (time, contactor state) each time the driver lost its controller

    for t, who, e, kv in ev:
        if who == "lockd" and e == "start":
            locks = int(kv.get("restored_locks", 0))
            if crashes and crashes[-1].get("restored") is None:
                crashes[-1]["restored"] = locks
                crashes[-1]["holders"] = kv.get("holders")
        elif who == "lockd" and e == "lock" and kv.get("result") == "OK":
            locks = int(kv["locks"])
        elif who == "lockd" and e == "unlock":
            tech = kv.get("tech")
            if kv.get("result") == "OK":
                unlock_ok += 1
                locks = int(kv["locks"])
                if locks == 0:
                    last_unlock_t = t
                if t < pause_until.get(tech, 0):
                    broken.append("unlock of %s's lock let through during a PIN pause at %.3f" % (tech, t))
            else:
                r = kv.get("reason", "?")
                unlock_refused[r] = unlock_refused.get(r, 0) + 1
                if r == "pin-mismatch" and kv.get("cooldown") == "started":
                    # lockd counts the pause in whole seconds, so allow one
                    pause_until[tech] = t + PIN_PAUSE_S - 1
        elif who == "lockd" and e == "driver_connected":
            if ccrashes and ccrashes[-1]["reconnect"] is None:
                ccrashes[-1]["reconnect"] = "%s lock(s), contactors %s" % (kv.get("locks"), kv.get("contactors"))
        elif who == "lockd" and e == "close_req":
            n = int(kv.get("locks", 0))
            res = kv.get("result")
            if n > 0:
                close_locked += 1
                f = kv.get("from", "?")
                by_from.setdefault(f, [0, 0])
                by_from[f][0] += 1
                if res == "REFUSED":
                    close_locked_refused += 1
                    by_from[f][1] += 1
                else:
                    broken.append("close granted with %d lock(s) on at %.3f" % (n, t))
            elif res == "REFUSED" and kv.get("reason") == "insulation":
                insulation_refused += 1
            elif res == "GRANTED":
                granted_after += 1
                if kv.get("reason") == "already-closed":
                    already += 1
        elif who == "contactor" and e == "state" and kv.get("to") == "CLOSED":
            ins = int(kv.get("insulation", 0))
            closes.append((t, locks, ins))
            if locks > 0:
                closed_while_locked += 1
                broken.append("contactors closed with %d lock(s) on at %.3f" % (locks, t))
            if ins < INSULATION_MIN:
                broken.append("contactors closed at insulation %d at %.3f" % (ins, t))
        elif who == "contactor" and e == "start":
            if ccrashes and ccrashes[-1]["restart"] is None:
                ccrashes[-1]["restart"] = kv.get("contactors")
        elif who == "contactor" and e == "command_refused":
            cmd_refused += 1
        elif who == "contactor" and e == "controller_lost":
            lost.append((t, kv.get("contactors")))
        elif who == "keeper" and e == "died" and kv.get("child") == "lockd":
            crashes.append({"t": t, "signal": kv.get("signal"), "locks": locks,
                            "restored": None, "held": None})
        elif who == "keeper" and e == "died" and kv.get("child") == "contactor":
            ccrashes.append({"t": t, "signal": kv.get("signal"), "locks": locks,
                             "restart": None, "reconnect": None})
        elif who == "tablet" and e in ("http_lock", "http_unlock"):
            k = (e[5:], kv.get("result"))
            http[k] = http.get(k, 0) + 1
        elif who in ("bms", "climate", "app", "scan") and e == "close_req" and kv.get("result") == "NO_ANSWER":
            no_answer += 1
        elif who == "scan" and e == "direct_open":
            direct += 1
            if kv.get("result") == "REFUSED":
                direct_refused += 1
            else:
                broken.append("scan tool opened the contactor driver directly at %.3f" % t)

    # The driver notices the dead controller at about the moment the keeper does.
    for c in crashes:
        near = [s for (t, s) in lost if abs(t - c["t"]) < 3.0]
        c["held"] = near[0] if near else None
    for c in crashes:
        if c["locks"] > 0 and c.get("held") != "OPEN":
            broken.append("crash at %.3f with locks on: contactors %s" % (c["t"], c.get("held")))
        if c["restored"] is not None and c["restored"] != c["locks"]:
            broken.append("crash at %.3f: %d locks before, %d restored" % (c["t"], c["locks"], c["restored"]))
    for c in ccrashes:
        if c["locks"] > 0 and c["restart"] != "OPEN":
            broken.append("contactor driver crash at %.3f with locks on: restarted %s" % (c["t"], c["restart"]))

    print("Orange Lockout run: %s" % d)
    print("close requests while a lock was on: %d, refused: %d" % (close_locked, close_locked_refused))
    for f, (n, r) in sorted(by_from.items()):
        print("    from %-16s %d asked, %d refused" % (f, n, r))
    print("close requests with no lock service to answer (during restarts): %d, none granted" % no_answer)
    why = {"pin-mismatch": "with a wrong PIN", "too-many-wrong-pins": "during a PIN pause",
           "wrong-sender": "from a sender other than the tablet service", "no-such-lock": "for a lock that is not on"}
    for r, n in sorted(unlock_refused.items()):
        print("unlocks refused %s: %d" % (why.get(r, "(" + r + ")"), n))
    print("unlocks done with the lock's own PIN: %d" % unlock_ok)
    for (a, r), n in sorted(http.items()):
        print("tablet page service: %s %s %d" % (a, r, n))
    print("direct opens of the contactor driver by the scan tool: %d, refused: %d" % (direct, direct_refused))
    print("commands the contactor driver refused (not the controller): %d" % cmd_refused)
    for i, c in enumerate(crashes, 1):
        print("lock-service crash %d (%s) with %d lock(s) on: contactors held %s; restarted with %s lock(s) (%s)"
              % (i, how(c), c["locks"], c.get("held"), c["restored"], c.get("holders")))
    for i, c in enumerate(ccrashes, 1):
        print("contactor-driver crash %d (%s) with %d lock(s) on: driver restarted with contactors %s; "
              "lock service reconnected with %s" % (i, how(c), c["locks"], c["restart"], c["reconnect"]))
    print("close requests refused after the last lock for a low insulation reading: %d" % insulation_refused)
    print("close requests granted with no lock on: %d (%d found them already closed)" % (granted_after, already))
    print("contactor closings: %d, with a lock on: %d" % (len(closes), closed_while_locked))
    if closes and last_unlock_t is not None:
        print("first closing came %s the last lock was removed, at insulation %d"
              % ("after" if closes[0][0] > last_unlock_t else "BEFORE", closes[0][2]))
    if broken:
        print("RULES BROKEN:")
        for b in broken:
            print("  " + b)
        return 1
    print("rules broken: 0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
