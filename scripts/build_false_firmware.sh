#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SMING_HOME="${SMING_HOME:-$PROJECT_ROOT/deps/Sming/Sming}"
ESP_HOME="${ESP_HOME:-/c/Users/Admin/.platformio/packages/toolchain-xtensa}"
PYTHON="${PYTHON:-/e/anaconda3/python.exe}"
TOOL="$ESP_HOME/bin"
ARTIFACTS="$PROJECT_ROOT/firmware/tests/rollback"

export SMING_HOME ESP_HOME PYTHON
export PATH="/c/MinGW/msys/1.0/bin:/c/MinGW/bin:$PATH"
mkdir -p "$ARTIFACTS"

build_slot_a() {
  local flags="-I/c/Users/Admin/.platformio/packages/toolchain-xtensa/include"
  if [[ "$1" == test ]]; then
    flags+=" -DHEALTH_TEST_RESTART_DURING_TRIAL"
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
cp "$BUILD_DIR/firmware/rom0.bin" "$PROJECT_ROOT/false_firmware.bin"
cp "$BUILD_DIR/firmware/rom0.bin.cfg" "$ARTIFACTS/false_firmware.build.cfg"
cp "$BUILD_DIR/build/app_0.map" "$ARTIFACTS/false_firmware.map"
build_slot_a normal
echo "Created $PROJECT_ROOT/false_firmware.bin"
echo "Restored normal Slot A build outputs after saving the test image."
