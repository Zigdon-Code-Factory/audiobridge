#!/bin/sh
# Builds libaudiobridge_macos.a (CoreAudio engine + Opus + mbedTLS) into
# flutter_app/build/macos-native/. Invoked from the macOS Runner target's
# "Build Native Audio Engine" Xcode build phase.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ARCH_LIST="${ARCHS:-$(uname -m)}"
DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-12.0}"
OUT_DIR="$SCRIPT_DIR/../../build/macos-native"
BUILD_DIR="$OUT_DIR/cmake"

PATH="/opt/homebrew/bin:/usr/local/bin:/Applications/CMake.app/Contents/bin:$PATH"
if ! command -v cmake >/dev/null 2>&1; then
  echo "error: CMake is required to build the AudioBridge audio engine. Install it with: brew install cmake" >&2
  exit 1
fi
DEVELOPER_DIR="${DEVELOPER_DIR:-$(xcode-select -p)}"

set -- $ARCH_LIST
if [ "$#" -eq 1 ]; then
  PROCESSOR="$1"
  OPUS_INTRINSICS_OFF=OFF
else
  PROCESSOR="arm64"
  OPUS_INTRINSICS_OFF=ON
fi
CMAKE_ARCHS=$(echo "$ARCH_LIST" | tr ' ' ';')

STAMP="macosx|$CMAKE_ARCHS|$DEPLOYMENT_TARGET"
if [ ! -f "$BUILD_DIR/CMakeCache.txt" ] || [ "$(cat "$BUILD_DIR/.ab_config" 2>/dev/null)" != "$STAMP" ]; then
  rm -rf "$BUILD_DIR"
  mkdir -p "$BUILD_DIR"
  env -i PATH="$PATH" HOME="$HOME" DEVELOPER_DIR="$DEVELOPER_DIR" \
    cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" \
      -DCMAKE_OSX_ARCHITECTURES="$CMAKE_ARCHS" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
      -DCMAKE_SYSTEM_PROCESSOR="$PROCESSOR" \
      -DCMAKE_BUILD_TYPE=Release \
      -DOPUS_DISABLE_INTRINSICS="$OPUS_INTRINSICS_OFF" \
      -DAB_OUTPUT_DIR="$OUT_DIR"
  echo "$STAMP" > "$BUILD_DIR/.ab_config"
fi

JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
env -i PATH="$PATH" HOME="$HOME" DEVELOPER_DIR="$DEVELOPER_DIR" \
  cmake --build "$BUILD_DIR" --target audiobridge_macos --parallel "$JOBS"

echo "AudioBridge macOS native engine: $OUT_DIR/libaudiobridge_macos.a"
