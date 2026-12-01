#!/bin/sh
# Builds libaudiobridge_ios.a (audio engine + Opus + mbedTLS) for the platform Xcode is
# building, into flutter_app/build/ios-native/<platform>/. Runs from the Runner target's
# "Build native audio engine" phase, so `flutter run` and Xcode builds both pick it up.
# Manual use from flutter_app/:  sh ios/native/build_native.sh
# Requires CMake (brew install cmake). The first build downloads Opus and mbedTLS.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PLATFORM="${PLATFORM_NAME:-iphoneos}"
ARCH_LIST="${ARCHS:-arm64}"
DEPLOYMENT_TARGET="${IPHONEOS_DEPLOYMENT_TARGET:-13.0}"
OUT_DIR="$SCRIPT_DIR/../../build/ios-native/$PLATFORM"
BUILD_DIR="$OUT_DIR/cmake"

case "$PLATFORM" in
  iphoneos|iphonesimulator) ;;
  *) echo "error: AudioBridge native engine: unsupported platform '$PLATFORM'" >&2; exit 1 ;;
esac

# Xcode build phases get a minimal PATH; add the usual CMake install locations.
PATH="/opt/homebrew/bin:/usr/local/bin:/Applications/CMake.app/Contents/bin:$PATH"
if ! command -v cmake >/dev/null 2>&1; then
  echo "error: CMake is required to build the AudioBridge audio engine. Install it with: brew install cmake" >&2
  exit 1
fi
# Xcode sets DEVELOPER_DIR; manual runs use the selected Xcode.
DEVELOPER_DIR="${DEVELOPER_DIR:-$(xcode-select -p)}"

# Opus picks its SIMD code from the target processor. Multi-arch (simulator) builds use
# plain C so one configure can serve both architectures.
set -- $ARCH_LIST
if [ "$#" -eq 1 ]; then
  PROCESSOR="$1"
  OPUS_INTRINSICS_OFF=OFF
else
  PROCESSOR="arm64"
  OPUS_INTRINSICS_OFF=ON
fi
CMAKE_ARCHS=$(echo "$ARCH_LIST" | tr ' ' ';')

# Reconfigure when the architecture or deployment target changes.
STAMP="$PLATFORM|$CMAKE_ARCHS|$DEPLOYMENT_TARGET"
if [ ! -f "$BUILD_DIR/CMakeCache.txt" ] || [ "$(cat "$BUILD_DIR/.ab_config" 2>/dev/null)" != "$STAMP" ]; then
  rm -rf "$BUILD_DIR"
  mkdir -p "$BUILD_DIR"
  # Run CMake outside Xcode's build-setting environment so it configures a clean
  # iOS cross build instead of inheriting the app target's flags.
  env -i PATH="$PATH" HOME="$HOME" DEVELOPER_DIR="$DEVELOPER_DIR" \
    cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" \
      -DCMAKE_SYSTEM_NAME=iOS \
      -DCMAKE_OSX_SYSROOT="$PLATFORM" \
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
  cmake --build "$BUILD_DIR" --target audiobridge_ios --parallel "$JOBS"

echo "AudioBridge native engine: $OUT_DIR/libaudiobridge_ios.a"
