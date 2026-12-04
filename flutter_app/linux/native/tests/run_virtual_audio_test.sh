#!/usr/bin/env bash
# Start a separate, user-private PulseAudio daemon with only virtual devices.
# Never record from a physical microphone or change the running desktop mixer.
set -euo pipefail
if [[ $# == 1 ]]; then
  test_command=("$(realpath "$1")" --audio)
elif [[ $# -gt 1 && "$1" == -- ]]; then
  shift
  test_command=("$@")
else
  echo "Usage: $0 /path/to/linux_client_test | -- command [args...]" >&2
  exit 2
fi
tmp=$(mktemp -d)
pid=
cleanup() {
  if [[ -n "$pid" ]]; then
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  fi
  rm -rf -- "$tmp"
}
trap cleanup EXIT
mkdir -m 700 "$tmp/runtime" "$tmp/state" "$tmp/config" "$tmp/data"
export PULSE_RUNTIME_PATH="$tmp/runtime" PULSE_STATE_PATH="$tmp/state"
export XDG_CONFIG_HOME="$tmp/config" XDG_DATA_HOME="$tmp/data"
unset PULSE_SERVER PULSE_SINK PULSE_SOURCE
cat > "$tmp/virtual.pa" <<EOF
.fail
load-module module-native-protocol-unix socket=$tmp/socket auth-anonymous=1
load-module module-null-sink sink_name=ab_test_output rate=48000 channels=2
load-module module-remap-source master=ab_test_output.monitor source_name=ab_test_mic channels=1 master_channel_map=front-left channel_map=mono remix=no
set-default-sink ab_test_output
set-default-source ab_test_mic
EOF
module_args=()
if [[ -n "${PULSE_TEST_MODULE_DIR:-}" ]]; then
  module_args=("--dl-search-path=$PULSE_TEST_MODULE_DIR")
fi
"${PULSE_TEST_BINARY:-pulseaudio}" --daemonize=no --use-pid-file=no \
  --exit-idle-time=-1 --log-target="file:$tmp/server.log" \
  "${module_args[@]}" -nF "$tmp/virtual.pa" &
pid=$!
export PULSE_SERVER="unix:$tmp/socket"
for _ in {1..50}; do
  if pactl info >/dev/null 2>&1; then break; fi
  if ! kill -0 "$pid" 2>/dev/null; then break; fi
  sleep .1
done
if ! pactl info >/dev/null 2>&1; then
  cat "$tmp/server.log" >&2
  exit 1
fi
# Explicitly check our test server devices before exercising capture.
pactl list short sources | grep -q ab_test_mic
if ! "${test_command[@]}"; then
  cat "$tmp/server.log" >&2
  pactl list sink-inputs >&2
  exit 1
fi
