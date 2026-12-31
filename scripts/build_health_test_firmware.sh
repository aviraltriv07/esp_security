#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SMING_HOME="${SMING_HOME:-$PROJECT_ROOT/deps/Sming/Sming}"
ESP_HOME="${ESP_HOME:-/c/Users/Admin/.platformio/packages/toolchain-xtensa}"
PYTHON="${PYTHON:-/e/anaconda3/python.exe}"
TOOL="$ESP_HOME/bin"
ARTIFACTS="$PROJECT_ROOT/firmware/tests/rollback"

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 never-confirm|wifi-unavailable|init-failure|progress-stall|service-failure" >&2
  exit 2
fi

case "$1" in
  never-confirm)
    macro="HEALTH_TEST_NEVER_CONFIRM"
    extra="-DOTA_HEALTH_CONFIRM_TIMEOUT_MS=20000"
    ;;
  wifi-unavailable)
    macro="HEALTH_TEST_WIFI_UNAVAILABLE"
    extra="-DOTA_HEALTH_CONFIRM_TIMEOUT_MS=20000"
    ;;
  init-failure)
    macro="HEALTH_TEST_INIT_FAILURE"
    extra=""
    ;;
  progress-stall)
    macro="HEALTH_TEST_STOP_PROGRESS"
    extra="-DOTA_HEALTH_PROGRESS_TIMEOUT_MS=10000 -DOTA_HEALTH_CONFIRM_TIMEOUT_MS=30000"
    ;;
  service-failure)
    macro="HEALTH_TEST_REQUIRED_SERVICE_FAILURE"
    extra=""
    ;;
  *)
    echo "Unknown health test: $1" >&2
    exit 2
    ;;
esac

export SMING_HOME ESP_HOME PYTHON
export PATH="/c/MinGW/msys/1.0/bin:/c/MinGW/bin:$PATH"
mkdir -p "$ARTIFACTS"

build_slot_a() {
  local flags="-I/c/Users/Admin/.platformio/packages/toolchain-xtensa/include"
  if [[ "$1" != normal ]]; then
    flags+=" -D$macro $extra"
  fi
  make -C "$PROJECT_ROOT/firmware/slot_a" \
    USER_CFLAGS="$flags" \
    RBOOT_BIG_FLASH=1 \
    CC="$TOOL/xtensa-lx106-elf-gcc" \
    CXX="$TOOL/xtensa-lx106-elf-g++" \
    AS="$TOOL/xtensa-lx106-elf-gcc" \
    AR="$TOOL/xtensa-lx106-elf-ar" \
    LD="$TOOL/xtensa-lx106-elf-gcc" \
    OBJCOPY="$TOOL/xtensa-lx106-elf-objcopy" \
    OBJDUMP="$TOOL/xtensa-lx106-elf-objdump" \
    NM="$TOOL/xtensa-lx106-elf-nm" \
    GDB="$TOOL/xtensa-lx106-elf-gdb"
}

build_slot_a test
BUILD_DIR="$PROJECT_ROOT/firmware/slot_a/out/Esp8266/debug"
cp "$BUILD_DIR/firmware/rom0.bin" "$ARTIFACTS/$1.bin"
cp "$BUILD_DIR/firmware/rom0.bin.cfg" "$ARTIFACTS/$1.build.cfg"
cp "$BUILD_DIR/build/app_0.map" "$ARTIFACTS/$1.map"
build_slot_a normal
echo "Created $ARTIFACTS/$1.bin"
echo "Restored normal Slot A build outputs. Sign the image with sign_firmware.py before use."
