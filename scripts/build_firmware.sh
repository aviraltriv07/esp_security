#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export SMING_HOME="$ROOT_DIR/deps/Sming/Sming"
export ESP_HOME="/c/Users/Admin/.platformio/packages/toolchain-xtensa"
export PYTHON="/e/anaconda3/python.exe"
TOOL="$ESP_HOME/bin"

for slot in slot_a slot_b; do
  echo "=== Building $slot ==="
  make -C "$ROOT_DIR/firmware/$slot" \
    USER_CFLAGS="-I$ESP_HOME/include" \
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
done
