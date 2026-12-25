# Architecture and build foundation

## Framework and build environment

Use Sming 6.2.0 with its integrated rBoot component. The checkout is pinned at `deps/Sming`; `SMING_HOME` points to `deps/Sming/Sming`. The native Windows build uses MinGW Make 3.81 and the installed PlatformIO Xtensa LX106 GCC 10.3.0 package. No framework reinstall was needed for the successful retry.

## Build result

The official `deps/Sming/samples/Basic_Ota` example built successfully. Sming's locally built `esptool2.exe` ran during image creation. The stock output contains `rboot.bin` and `rom0.bin`; this sample deliberately reuses one linked image for both slots because `0x2000` and `0x102000` share the same low 20-bit offset.

Build with `RBOOT_BIG_FLASH=1`. Generated `debug.mk` confirms that setting, and generated app flags include `-DBOOT_BIG_FLASH`. The Windows awk helper otherwise misreads the hexadecimal second ROM address.

The Stage 1 app variants are in `firmware/slot_a` and `firmware/slot_b`. Both use the same official `ota.hw` configuration and partition table. Slot A compiles a 100 ms GPIO2 LED toggle into `rom0.bin`; Slot B compiles a 1000 ms toggle and emits `rom1.bin`. The linker scripts use `0x40202010` as the mapped code base, corresponding to flash offset `0x2000` in each 1 MiB bank. See `docs/led_test.md` for details and limits.

## rBoot slot behavior

The firmware calls `rboot_get_current_rom()` and `rboot_get_config()` to print its running slot and configured flash address over Serial. It calculates the other slot as the update target but does not change rBoot state. A future update manager must write and verify the inactive partition before selecting it with `rboot_set_current_rom()`; this Stage 1 LED test does not implement the updater.

## Hardware safety

The 4 MiB backup and verified memory map are recorded in `docs/flash_layout.md`. No physical write operation has been performed. Do not invoke `make flash`, `erase_flash`, or `write_flash` until the user explicitly approves the reviewed command and map.
