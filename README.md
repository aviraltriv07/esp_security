# ESP8266 ESP-12F Stage 1: rBoot A/B

## Current status

- Board identified as ESP8266EX on COM8 with a CH340 adapter; flash is 4 MiB.
- Full 4 MiB backup is in the Codex task outputs folder and remains untouched.
- Official Sming 6.2.0 source is checked out at `deps/Sming`; the official `samples/Basic_Ota` build configuration resolved to the measured 4 MiB part.
- The generated partition table and `hwconfig.mk` confirm two 992 KiB ROM partitions at `0x2000` and `0x102000`, SPIFFS areas, and SDK data regions.
- The unmodified sample build did not finish. Windows Smart App Control blocked the locally built `esptool2.exe` under an enforced Code Integrity policy. WSL is not installed, so no approved alternate build environment is currently available. No rBoot or application ROM binaries were produced, and no board flash writes occurred. See `docs/build_failure.md`.

## Build environment

PlatformIO Core 6.2.0 remains installed. Sming 6.2.0 is used because Sming integrates rBoot and creates linker scripts and ROM images from explicit hardware partition settings. The installed MinGW Make 3.81 and PlatformIO LX106 GCC 10.3.0 were used for the build attempt. The final image helper was blocked by Windows Application Control, so the build is not yet complete.

For the official Windows installation procedure and build notes, see `docs/architecture.md`. For the resolved partition layout, see `docs/flash_layout.md`.

## Safety

Do not flash until the helper is available under the machine's application-control policy and both LED variants produce verified ROM images. The existing backup is not to be overwritten. SHA-256 readback checks later will establish integrity, not authenticity. ESP8266 has no hardware-enforced secure boot or flash encryption, and ROM UART download mode can bypass application-level update rules.

