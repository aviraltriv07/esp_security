# Sming build diagnosis and final correction

The existing native Windows toolchain built Sming 6.2.0 and ran its locally built `esptool2.exe` successfully after Smart App Control was disabled by the user. No WSL or official prebuilt helper was needed.

## rBoot big-flash correction

The generated app build had `RBOOT_BIG_FLASH=1` and `-DBOOT_BIG_FLASH`, but inspection showed Sming's rBoot sub-build did not receive the define. That first bootloader did not contain its `rBoot Option: Big flash` diagnostic. Before the first write, I added the variable to Sming's rBoot build hash/export list and passed `-DBOOT_BIG_FLASH` into the rBoot Makefile when enabled. The final 1,968-byte bootloader contains the diagnostic and its serial log confirms Big flash mode.

## no-network startup correction

The first custom projects retained cached `DISABLE_NETWORK=1` and linked `esp_no_wifi`. After installation, rBoot found both slots but the app raised `Fatal exception (0)` at `0x4020C6D0`; the linker map identified that address as `set_pll()`. A minimal Slot A diagnostic image reproduced it. The unmodified Basic_Ota image booted under the same loader and table. The custom projects now explicitly set `DISABLE_NETWORK := 0` and `DISABLE_WIFI := 0`, use normal Sming startup, and disable the default softAP in `init()`. The final A/B serial test passed with no exception or softAP startup message.

## Build settings

`SMING_HOME` must point at `deps/Sming/Sming` in MSYS path format. The project explicitly enables big flash for all three builds. Native build environment and commands are recorded in previous project notes; no system security feature was changed during build work.

The final images are 243,936 bytes each. Generated linker scripts use `0x40202010`, and the final rBoot config readback is `current_rom=0`, `count=2`, `rom0=0x2000`, `rom1=0x102000`.
