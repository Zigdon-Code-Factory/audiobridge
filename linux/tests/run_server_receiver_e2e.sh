#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 2 || "${XDG_DATA_HOME:-}" != /tmp/* || "${PULSE_SERVER:-}" != unix:/tmp/* ]]; then
  echo "Use the isolated virtual audio wrapper with server and receiver test binaries." >&2
  exit 2
fi
server=$(realpath "$1")
receiver=$(realpath "$2")
data="$XDG_DATA_HOME/audiobridge-server"
mkdir -m 700 "$data"
# Synthetic test PSK; never touch the actual desktop's pairings.
printf -v key '%064d' 0; key=${key//0/a}
printf 'linux-e2e-receiver|Linux E2E Receiver|%s|v2:%s|admin\n' "$(date +%s)" "$key" > "$data/approved_peers.txt"
chmod 600 "$data/approved_peers.txt"
xvfb-run -a "$server" --integration-test >"$data/server-test.log" 2>&1 &
pid=$!
cleanup(){ if [[ -n "$pid" ]];then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi; }
trap cleanup EXIT
for _ in {1..100}; do
  [[ -s "$data/smoke-port" ]] && break
  kill -0 "$pid" || break
  sleep .1
done
if [[ ! -s "$data/smoke-port" ]];then cat "$data/server-test.log" >&2;exit 1;fi
if ! "$receiver" "$(cat "$data/smoke-port")"; then cat "$data/server-test.log" >&2; exit 1;fi
wait "$pid"
pid=
cat "$data/server-test.log"
