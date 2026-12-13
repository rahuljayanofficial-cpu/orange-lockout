# Orange Lockout

An electric car stays powered down while any technician still holds a lock, even when it wakes itself to charge.

Electric cars switch their high voltage on by themselves: to top up the 12 V battery, to warm the cabin when the owner's app asks, or when a scan tool runs a routine. In a workshop that can happen while someone is working near the orange high-voltage cables. Orange Lockout runs on the car's QNX 8.0 gateway. Each technician places their own lock, and only they can remove it. While any lock is on, every request to close the high-voltage contactors is refused, whoever sends it. When the last lock comes off, the contactors close only if the insulation reading is safe.

Status: milestone 1 (the services and the scenario run on QNX 8.0 in QEMU). The tablet page comes next.

## How it works

Five programs, each its own QNX process under its own user id:

| Program | User | Job |
|---|---|---|
| `contactor` | 3001 | Simulated contactor driver, a resource manager: `/dev/hv/contactor` (commands), `/dev/hv/status` (read-only), `/dev/hv/insulation` (simulation knob, root only) |
| `lockd` | 3002 | The lock service, a resource manager at `/dev/hv/lock`: places and removes locks, answers close requests, and is the only process the contactor driver obeys |
| `requester` | 3003-3005 | The battery manager (12 V top-up), the owner's app link (cabin warming) and a scan tool, each asking to close the contactors |
| `hvtech` | 3006 | The technicians' tablet service, command-line form: `hvtech lock asha 4821`, `hvtech unlock asha 4821`, `hvtech status` |
| `keeper` | root | Starts the driver and the lock service, and restarts whichever dies |

### Where QNX does the work

- **Only the lock service can drive the contactors.** `/dev/hv/contactor` is created with mode 0600 for user 3002, and `c_open()` in [src/contactor.c](src/contactor.c) also refuses any opener whose kernel-reported user is not 3002 (`iofunc_client_info_ext()`), and any second connection while one is open. `c_devctl()` reads the sender again from the kernel for every command and refuses anyone but that one connection. The scan tool tries to open the driver directly on every request and is refused (`EV=direct_open result=REFUSED` in `scan.log`).
- **Identity comes from the kernel, not the message.** `lockd` logs and decides on the user id the kernel reports for each sender (`sender()` in [src/lockd.c](src/lockd.c)). Only user 3006 (the tablet service) may place or remove locks. A requester's own words (`why=`) are logged but never used to decide.
- **Message passing.** Every request is a `devctl()` to a resource manager: the requester blocks until `lockd` answers, and `lockd` blocks on the driver in the same way.
- **A crash cannot close the contactors.** When `lockd` dies, the kernel closes its connection to the driver; `c_close_ocb()` logs `EV=controller_lost ... contactors=OPEN held` and the driver refuses every command until a new lock service connects. `keeper` sees the death through `waitpid()` and starts a new `lockd`, which attaches its path first, then loads the locks from `/data/hvlock/locks.db` before it answers anyone (requests queue in its channel meanwhile).
- **Locks survive restarts.** `save_locks()` writes the table to a temporary file, calls `fsync()`, then renames it over the database, before a lock or an unlock is confirmed. The PIN itself is never stored: only a salted hash.
- **Two independent interlocks.** `lockd` refuses a close when the insulation reading is below 500 ohm/V, and the driver refuses it again on its own.

## Build

Needs QNX SDP 8.0 (qcc 12.2). Load the SDP environment, then:

```
make            # QNX 8.0 x86_64, output in build-x86_64/
```

On Windows: `call <SDP>\qnxsdp-env.bat` in cmd, then `make` in this folder.

## Run on QNX 8.0 in QEMU

Target: a QNX 8.0 x86_64 image made with `mkqnximage --type=qemu` (sshd with a root key, a writable `/data`), booted in QEMU with port 22 forwarded to the host.

```
QNX_SSH_PORT=<forwarded port> QNX_SSH_KEY=<target root key> scripts/qemu_run.sh scripts/m1_scenario.sh out/m1
python tools/count_run.py out/m1
```

`qemu_run.sh` copies the programs to `/data/hv/bin`, runs the scenario as root and copies the logs back. `count_run.py` merges the logs by time and prints the counts; it exits 1 if any rule was broken.

## License

MIT, see [LICENSE](LICENSE).
