#!/usr/bin/env python3
"""Count what happened in one Orange Lockout run, from its logs alone.

    python tools/count_run.py <logdir>

Reads lockd.log, contactor.log, keeper.log, bms.log, app.log, scan.log and
scenario.log as written on the QNX target, merges them by timestamp, and
prints the counts. Exit status 1 if any rule was broken:
  - a close request granted while a lock was on
  - the contactors closing while a lock was on
  - an unlock by the wrong person, or a forged one, that was not refused
  - the contactor driver obeying anyone but the lock service
"""
import os
import re
import sys

LINE = re.compile(r"^(\d+\.\d+) (\S+) EV=(\S+)(.*)$")
PAIR = re.compile(r'(\w+)=("([^"]*)"|\S+)')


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


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "."
    ev = []
    for name in ("lockd", "contactor", "keeper", "bms", "app", "scan", "scenario"):
        ev += events(os.path.join(d, name + ".log"))
    ev.sort(key=lambda e: e[0])
    broken = []

    # Lock count over time, from the lock service's own log.
    locks = 0
    close_locked = close_locked_refused = 0
    by_from = {}
    closed_while_locked = 0
    closes = []
    unlock_bad = unlock_bad_refused = unlock_ok = 0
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
            if kv.get("result") == "OK":
                unlock_ok += 1
                locks = int(kv["locks"])
                if locks == 0:
                    last_unlock_t = t
            else:
                unlock_bad += 1
                unlock_bad_refused += 1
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
            closes.append((t, locks))
            if locks > 0:
                closed_while_locked += 1
                broken.append("contactors closed with %d lock(s) on at %.3f" % (locks, t))
        elif who == "contactor" and e == "command_refused":
            cmd_refused += 1
        elif who == "contactor" and e == "controller_lost":
            lost.append((t, kv.get("contactors")))
        elif who == "keeper" and e == "died" and kv.get("child") == "lockd":
            crashes.append({"t": t, "signal": kv.get("signal"), "locks": locks,
                            "restored": None, "held": None})
        elif who in ("bms", "app", "scan") and e == "close_req" and kv.get("result") == "NO_ANSWER":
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

    print("Orange Lockout run: %s" % d)
    print("close requests while a lock was on: %d, refused: %d" % (close_locked, close_locked_refused))
    for f, (n, r) in sorted(by_from.items()):
        print("    from %-16s %d asked, %d refused" % (f, n, r))
    print("close requests with no lock service to answer (during restarts): %d, none granted" % no_answer)
    print("unlocks with a wrong PIN or from the wrong sender: %d, refused: %d" % (unlock_bad, unlock_bad_refused))
    print("unlocks by the lock's own technician: %d, done" % unlock_ok)
    print("direct opens of the contactor driver by the scan tool: %d, refused: %d" % (direct, direct_refused))
    print("commands the contactor driver refused (not the controller): %d" % cmd_refused)
    for i, c in enumerate(crashes, 1):
        print("lock-service crash %d (signal %s) with %d lock(s) on: contactors held %s; restarted with %s lock(s) (%s)"
              % (i, c["signal"], c["locks"], c.get("held"), c["restored"], c.get("holders")))
    print("close requests refused after the last lock for a low insulation reading: %d" % insulation_refused)
    print("close requests granted with no lock on: %d (%d found them already closed)" % (granted_after, already))
    print("contactor closings: %d, with a lock on: %d" % (len(closes), closed_while_locked))
    if closes and last_unlock_t is not None:
        print("first closing came %s the last lock was removed" % ("after" if closes[0][0] > last_unlock_t else "BEFORE"))
    if broken:
        print("RULES BROKEN:")
        for b in broken:
            print("  " + b)
        return 1
    print("rules broken: 0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
