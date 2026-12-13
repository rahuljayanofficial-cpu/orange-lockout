#!/usr/bin/env bash
# Copy the build to a running QNX 8.0 target over ssh, run a scenario there as
# root, and fetch its logs.
#   QNX_SSH_PORT=2222 QNX_SSH_KEY=~/.ssh/qnx_key scripts/qemu_run.sh scripts/m1_scenario.sh out/m1
# Build first with "make" (QNX SDP 8.0 environment loaded).
set -euo pipefail
cd "$(dirname "$0")/.."
SCEN=${1:?scenario script}
OUT=${2:?output folder for the logs}
PORT=${QNX_SSH_PORT:-2222}
KEY=${QNX_SSH_KEY:?set QNX_SSH_KEY to the target key}
KH=${QNX_KNOWN_HOSTS:-/dev/null}
ARCH=${ARCH:-x86_64}
O=(-i "$KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile="$KH" -o BatchMode=yes -o LogLevel=ERROR)
T=root@127.0.0.1

ssh "${O[@]}" -p "$PORT" "$T" 'rm -rf /data/hv && mkdir -p /data/hv/bin'
scp -q -O "${O[@]}" -P "$PORT" build-"$ARCH"/* "$T":/data/hv/bin/
scp -q -O "${O[@]}" -P "$PORT" "$SCEN" "$T":/data/hv/scenario.sh
ssh "${O[@]}" -p "$PORT" "$T" 'chmod 755 /data/hv/bin/*; sh /data/hv/scenario.sh /data/hv/bin /data/hvlog'
mkdir -p "$OUT"
scp -q -O "${O[@]}" -P "$PORT" "$T:/data/hvlog/*.log" "$OUT/"
ls -l "$OUT"
