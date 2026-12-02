#!/usr/bin/env bash
# Test pipewire-pulse in a disposable container WITHOUT physical audio devices.
set -euo pipefail
if [[ $# != 1 ]]; then
  echo "Usage: $0 /path/to/linux_client_test" >&2
  exit 2
fi
if [[ -e /dev/snd ]]; then
  echo "Run this test in a container without /dev/snd; do not start a second audio session on your desktop." >&2
  exit 2
fi
# Do not attach to the user's D-Bus or PipeWire session.
if [[ "${AB_PIPEWIRE_TEST_CHILD:-}" != 1 ]]; then
  exec dbus-run-session -- env AB_PIPEWIRE_TEST_CHILD=1 bash "$0" "$@"
fi
test_binary=$(realpath "$1")
tmp=$(mktemp -d)
pids=()
cleanup() {
  for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
  wait || true
  rm -rf -- "$tmp"
}
trap cleanup EXIT
mkdir -m 700 "$tmp/runtime" "$tmp/config" "$tmp/data"
export XDG_RUNTIME_DIR="$tmp/runtime" XDG_CONFIG_HOME="$tmp/config" XDG_DATA_HOME="$tmp/data"
export PIPEWIRE_RUNTIME_DIR="$XDG_RUNTIME_DIR"
unset PIPEWIRE_REMOTE PIPEWIRE_CORE PIPEWIRE_CONFIG_DIR WIREPLUMBER_CONFIG_DIR PULSE_SINK PULSE_SOURCE
export PULSE_SERVER="unix:$XDG_RUNTIME_DIR/pulse/native"
pipewire >"$tmp/pipewire.log" 2>&1 & pids+=("$!")
wireplumber >"$tmp/wireplumber.log" 2>&1 & pids+=("$!")
pipewire-pulse >"$tmp/pulse.log" 2>&1 & pids+=("$!")
for _ in {1..60}; do
  if pactl info >/dev/null 2>&1; then break; fi
  sleep .1
done
if ! pactl info | grep -qi PipeWire; then
  cat "$tmp/pipewire.log" "$tmp/wireplumber.log" "$tmp/pulse.log" >&2
  exit 1
fi
pactl load-module module-null-sink sink_name=ab_test_output rate=48000 channels=2
pactl load-module module-remap-source master=ab_test_output.monitor source_name=ab_test_mic channels=1 master_channel_map=front-left channel_map=mono remix=no
pactl set-default-sink ab_test_output
pactl set-default-source ab_test_mic
pactl list short sources | grep -q ab_test_mic
if ! "$test_binary" --audio; then
  cat "$tmp/pipewire.log" "$tmp/wireplumber.log" "$tmp/pulse.log" >&2
  exit 1
fi
