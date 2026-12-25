# Verified Sming flash layout and hardware status

## Prior Stage 1 hardware record and backup

| Item | Result |
|---|---|
| Adapter / port | CH340 / COM8 |
| Chip | ESP8266EX, 26 MHz crystal |
| Flash ID | Manufacturer `0x5E`, device `0x4016` |
| Capacity | 4 MiB = `0x400000` bytes |
| Mode / speed | DIO / 40 MHz |
| Existing backup | 4,194,304 bytes; SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244` |

## Current Stage 2 hardware state (2026-12-25)

- COM7 was identified by esptool v3.0 as ESP8266EX; flash ID `0x5E/0x4016`, 4 MiB, 26 MHz crystal.
- The ROM-downloader bootstrap wrote the updater-enabled Slot A image at `0x2000`, then changed only rBoot `current_rom` from 1 to 0 at config offset `0x1003`.
- The custom UART updater successfully switched A→B and B→A. Final live QUERY and rBoot readback select Slot 0 / Slot A (`current_rom=0`), with `rom0=0x2000`, `rom1=0x102000`, and `count=2`.
- Live 3 KiB partition-table read from `0x3FA000` matches the locally generated table byte-for-byte; each app slot is 992 KiB.
- The Slot A image readback and both custom-updater readbacks matched their expected SHA-256 values. No full-chip erase was run; bootloader, partition table, SPIFFS, RF/PHY/system data and the recorded backup were not targeted. LED blinking was not visually checked.

## Resolved 4 MiB map

Addresses and sizes come from the generated Basic_Ota `hwconfig.mk` and partition table; the current live partition-table readback matches that generated table.

| Region | Start | End (exclusive) | Size | Purpose |
|---|---:|---:|---:|---|
| rBoot loader | `0x000000` | `0x001000` | 4 KiB sector | Bootloader; current image 1,968 bytes |
| rBoot config | `0x001000` | `0x002000` | 4 KiB | rBoot writes/updates its config from the table |
| ROM slot 0 | `0x002000` | `0x0FA000` | `0xF8000` = 992 KiB | A image at `0x2000` |
| Gap | `0x0FA000` | `0x102000` | 32 KiB | Bank/slot alignment |
| ROM slot 1 | `0x102000` | `0x1FA000` | `0xF8000` = 992 KiB | B image at `0x102000` |
| Gap | `0x1FA000` | `0x200000` | 24 KiB | End of second 1 MiB bank |
| SPIFFS 0 | `0x200000` | `0x280000` | 512 KiB | OTA sample partition |
| SPIFFS 1 | `0x280000` | `0x300000` | 512 KiB | OTA sample partition |
| Unassigned | `0x300000` | `0x3FA000` | 1,016 KiB | Unassigned by this build |
| Partition table | `0x3FA000` | `0x3FAC00` | 3 KiB | rBoot discovers slot addresses here |
| Alignment gap | `0x3FAC00` | `0x3FB000` | 1 KiB | Reserved alignment |
| RF calibration | `0x3FB000` | `0x3FC000` | 4 KiB | SDK data; preserved |
| PHY init | `0x3FC000` | `0x3FD000` | 4 KiB | Default SDK init data written at `0x3FC000` |
| SDK system parameters | `0x3FD000` | `0x400000` | 12 KiB | Preserved |

The Stage 1 app images were 243,936 bytes (`0x3B8E0`) each. The Stage 2 updater-enabled images are 249,344 bytes each; both fit within their 992 KiB slots. The targeted ROM bootstrap's sector-rounded span stayed within Slot A. Neither app overlaps the config sector, the other slot, SPIFFS, partition table, RF calibration, PHY init or SDK parameters.

## rBoot configuration and big flash

The Stage 1 boot log says `rBoot Option: Big flash`, finds `rom0 @ 0x00002000` and `rom1 @ 0x00102000`, then boots ROM 0. The final Stage 2 readback from `0x1000` reports `magic=0xE1`, `version=1`, `current_rom=0`, `count=2`, and both verified addresses.

Sming's build flag alone originally enabled big flash in the app but not the rBoot sub-build. The project now passes `RBOOT_BIG_FLASH` into that sub-build and adds `-DBOOT_BIG_FLASH` to its bootloader compile. The resulting bootloader diagnostic and actual boot log both confirm the correction.

## Required additional files and boot pins

The partition table at `0x3FA000` is required because rBoot scans it to learn the slot addresses. No prebuilt rBoot config blob is needed: the 4 KiB config sector at `0x1000` was set to erased (`0xFF`) data once, and rBoot initialized it from the table on boot. Sming's selected `esp_init_data_default.bin` (128 bytes) was written at the table's `phy_init` address, `0x3FC000`.

For normal flash boot, GPIO0 must be high, GPIO2 high or left to its pull-up, and GPIO15 low. For esptool's serial download mode, GPIO0 is pulled low while GPIO2 remains high and GPIO15 low. The ROM log reported flash boot mode `(3,7)` / `(3,6)` across resets, and rBoot ran. Pin voltages were not separately measured with a meter or logic analyzer.

See [docs/hardware_test_log.md](hardware_test_log.md) for the write sequence, serial results, and recovery command.
