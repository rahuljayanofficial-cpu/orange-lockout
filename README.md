# Orange Lockout

An electric car stays powered down while any technician still holds a lock, even when it wakes itself to charge.

Electric cars switch their high voltage on by themselves: to top up the 12 V battery, to warm the cabin on a departure timer or when the owner's app asks, or when a scan tool runs a routine. In a workshop that can happen while someone is working near the orange high-voltage cables. Orange Lockout runs on the car's QNX 8.0 gateway. Each technician places their own lock from a tablet page, and only their PIN removes it. While any lock is on, every request to close the high-voltage contactors is refused, whoever sends it. When the last lock comes off, the contactors close only if the insulation reading is safe. If the lock service or the contactor driver crashes, the contactors stay open and the locks come back.

Everything here runs on QNX 8.0 (x86_64, in QEMU), built with qcc (GCC 12.2.0) from QNX SDP 8.0: the services, the tablet page, one counted fault run ([docs/m2-run](docs/m2-run)) and the run behind the demo video ([docs/film-run](docs/film-run)).

## The tablet page

![The tablet page while two locks are on](docs/m2-run/shot-locked.png)

The gateway serves the page itself (`tablet`, port 8080). A technician types a name and a PIN to place a lock, and their PIN to remove it. The banner says whether high voltage is on and who is holding it off. The right side shows the contactors, the insulation reading, whether the lock service is answering, and the latest requests to close the contactors: who sent each one, why, and what happened to it. Three wrong PINs for a lock pause unlocks of that lock for 30 seconds. The pause is stored with the lock, so restarting the lock service does not lift it.

In [docs/m2-clicks](docs/m2-clicks), headless Microsoft Edge presses the page's own buttons while [scripts/page_demo.sh](scripts/page_demo.sh) runs ([tools/click_page.js](tools/click_page.js)): Chen places a lock and high voltage goes off, a wrong PIN is refused, Chen's own PIN removes the lock and power comes back.

| Wrong PINs: that lock pauses | Last lock off, insulation low: still off | Insulation safe: power back |
|---|---|---|
| ![](docs/m2-run/shot-pin-pause.png) | ![](docs/m2-run/shot-insulation-low.png) | ![](docs/m2-run/shot-power-on.png) |

## How it works

Six programs, each its own QNX process under its own user id:

| Program | User | Job |
|---|---|---|
| `contactor` | 3001 | Simulated contactor driver, a resource manager: `/dev/hv/contactor` (commands), `/dev/hv/status` (read-only), `/dev/hv/insulation` (simulation knob, root only) |
| `lockd` | 3002 | The lock service, a resource manager at `/dev/hv/lock`: places and removes locks, answers close requests, and is the only process the contactor driver obeys |
| `tablet` | 3006 | The technicians' tablet service: serves the page ([web/index.html](web/index.html)) and its small HTTP API (`/api/state`, `/api/lock`, `/api/unlock`), and passes locks and unlocks on to `lockd` |
| `requester` | 3003, 3007, 3004, 3005 | The car's battery manager (12 V top-up), its climate timer (cabin warming), the owner's app link and a scan tool, each asking to close the contactors |
| `hvtech` | 3006 | Command-line form of the same lock calls (`hvtech lock asha 4821`, `hvtech status`); `-u <uid>` sends as another user, to show that the lock service refuses it |
| `keeper` | root | Starts the driver, the lock service and the tablet service, and restarts whichever dies |

### Where QNX does the work

- **Only the lock service can drive the contactors.** `/dev/hv/contactor` is created with mode 0600 for user 3002, and `c_open()` in [src/contactor.c](src/contactor.c) also refuses any opener whose kernel-reported user is not 3002 (`iofunc_client_info_ext()`), and any second connection while one is open. `c_devctl()` reads the sender again from the kernel for every command and refuses anyone but that one connection. The scan tool tries to open the driver directly on every request and is refused (`EV=direct_open result=REFUSED` in `scan.log`).
- **Identity comes from the kernel, not the message.** `lockd` decides on the user id the kernel reports for each sender (`sender()` in [src/lockd.c](src/lockd.c)). Only user 3006, the tablet service, may place or remove locks, so the page's buttons reach `lockd` only through it. A requester's own words (`why=`) are logged and shown, but never used to decide.
- **Message passing.** Every request is a `devctl()` to a resource manager: the requester blocks until `lockd` answers, and `lockd` blocks on the driver the same way. The page's whole view of the car is one `DCMD_HVL_VIEW` message, whose reply goes back in two parts (`_RESMGR_NPARTS(2)` in `l_devctl()`).
- **A lock-service crash cannot close the contactors.** When `lockd` dies, the kernel closes its connection to the driver; `c_close_ocb()` logs `EV=controller_lost ... contactors=OPEN held` and the driver refuses every command until a new lock service connects. `keeper` sees the death through `waitpid()` and starts a new `lockd`, which attaches its path first, then loads the locks from `/data/hvlock/locks.db` before it answers anyone (requests queue in its channel meanwhile).
- **A driver crash cannot close them either.** When `contactor` dies, `keeper` restarts it and it powers up with the contactors open, as relays drop out without coil power. `lockd` notices the lost connection on its next call (`contactor()` in [src/lockd.c](src/lockd.c)), reconnects, and sends OPEN again while any lock is on (`EV=driver_connected locks=2 contactors=OPEN`).
- **Locks survive restarts.** `save_locks()` writes the table to a temporary file, calls `fsync()`, then renames it over the database, before a lock or an unlock is confirmed. The PIN itself is never stored, only a salted hash, and no log line contains a PIN.
- **A limit on wrong PINs.** `do_unlock()` counts wrong PINs per lock; the third starts a 30-second pause in which even the right PIN is refused. The count and the end of the pause are saved with the lock.
- **Two independent interlocks.** `lockd` refuses a close when the insulation reading is below 500 ohm/V, and the driver refuses it again on its own.

## In the demo video

The video (1:51) is one real run of [scripts/film_scenario.sh](scripts/film_scenario.sh) on QNX 8.0 in QEMU, its logs in [docs/film-run](docs/film-run). 0:00 the car is awake with high voltage on; 0:24 Asha places her lock on the page served from QNX and the contactors open; 0:32 the battery manager, climate timer, owner's app and scan tool are refused; 0:44 a wrong PIN is refused; 0:50 the lock service is killed: the page shows it started again with Asha's lock restored and the contactors open; 0:58 the last lock comes off but the insulation reading is low, so power stays off; 1:06 the reading is safe and power returns; 1:22 the counts from the run's logs; 1:27 the processes and users on the QNX target, with their log lines.

## The counted fault run

[scripts/m2_scenario.sh](scripts/m2_scenario.sh) runs on the QNX target as root. Asha and Ben place their locks through the tablet service. The battery manager, the climate timer, the owner's app and the scan tool keep asking to close the contactors. The lock service is killed twice and the contactor driver once while locks are on. Three wrong PINs pause Asha's lock; Ben removes his own lock; Asha removes the last one while the insulation reading is low, and power returns only when the reading is safe again. [tools/count_run.py](tools/count_run.py) counts everything from the logs alone ([docs/m2-run/counts.txt](docs/m2-run/counts.txt)):

| What happened | Count |
|---|---|
| Requests to close the contactors while a lock was on: battery manager 82, climate timer 44, owner's app 64, scan tool 52 | 242 asked, 242 refused |
| Requests sent while the lock service was restarting | 8, none granted |
| The scan tool opening the contactor driver directly | 84 tries, 84 refused |
| Unlocks with a wrong PIN, through the tablet page's service | 3 refused |
| Unlocks with the right PIN during the pause, before and after a lock-service restart | 2 refused |
| An unlock sent straight to the lock service by another user | 1 refused |
| Unlocks with the lock's own PIN, through the tablet page's service | 2 done |
| Lock service killed with 2 locks on, then with 1 | contactors held open both times; 2, then 1 lock restored |
| Contactor driver killed with 2 locks on | came back with the contactors open; the lock service reconnected and kept them open |
| Requests after the last lock while the insulation read 300 ohm/V | 72 refused |
| Contactor closings | 1, after the last lock came off, at 650 ohm/V (67 later requests found them already closed) |
| Rules broken | 0 |

## Limits

- The QNX image used here has no security policy (secpol) and no System Launch and Monitor. Separation rests on user ids, file modes and the explicit sender tests above, and `keeper` restarts services through `waitpid()`. A production gateway would give each process its own secpol type and abilities, and let SLM supervise them.
- Root is the trust boundary. A root process can become any user, kill any service or move the insulation knob; everything here assumes that root runs only the car maker's own code.
- The contactors, the insulation monitor and the four requesters are simulations. Nothing talks to a real car or CAN bus.
- The PIN is stored as a salted 64-bit FNV-1a hash: enough for a demo, not a password hash. The page uses plain HTTP on the gateway's own network, where a real workshop would want TLS and badges.
- The counters on the page start again with each lock service; the logs keep every event.
- No timings of QNX itself were measured or are published here. Every number is a count from our own logs.

## Build

Needs QNX SDP 8.0 (qcc 12.2). Load the SDP environment, then:

```
make            # QNX 8.0 x86_64: build-x86_64/contactor, lockd, tablet, keeper, requester, hvtech
```

On Windows: `call <SDP>\qnxsdp-env.bat` in cmd, then `make` in this folder.

## Run on QNX 8.0 in QEMU

Target: a QNX 8.0 x86_64 image made with `mkqnximage --type=qemu` (sshd with a root key, a writable `/data`), booted in QEMU with port 22 and port 8080 forwarded to the host.

```
QNX_SSH_PORT=<port forwarded to 22> QNX_SSH_KEY=<target root key> scripts/qemu_run.sh scripts/m2_scenario.sh out/m2
python tools/count_run.py out/m2
```

While it runs, open `http://127.0.0.1:<port forwarded to 8080>/` to watch the page. `qemu_run.sh` copies the programs and the page to `/data/hv`, runs the scenario as root and copies the logs back. `count_run.py` merges the logs by time and prints the counts; it exits 1 if any rule was broken. [scripts/m1_scenario.sh](scripts/m1_scenario.sh) is the shorter first-milestone run ([docs/m1-run](docs/m1-run)). To use the page by hand, run `scripts/page_demo.sh` the same way: it starts everything and leaves it running for 60 s. [scripts/film_scenario.sh](scripts/film_scenario.sh) is the run behind the video: a browser places and removes the lock on the page, and the script kills the lock service and moves the insulation reading.

## License

MIT, see [LICENSE](LICENSE).
