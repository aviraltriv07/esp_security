# Verified Sming flash layout

## Hardware probe

| Item | Result |
|---|---|
| Adapter / port | CH340 / COM8 |
| Chip | ESP8266EX, 26 MHz crystal |
| Flash ID | Manufacturer `0x5E`, device `0x4016` |
| Capacity | 4 MiB = `0x400000` bytes |
| Erase sector | 4 KiB = `0x1000` bytes |
| Probe tool | PlatformIO bundled esptool.py v3.0 |

A complete read of `0x000000` through `0x3FFFFF` produced exactly 4,194,304 bytes. The saved backup's SHA-256 is `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`.

## Sming 6.2.0 `Basic_Ota` resolved layout

This table comes from the generated `samples/Basic_Ota/out/Esp8266/debug/hwconfig.mk` and `partitions.bin`, after applying the official `ota.hw` -> `spiffs-two-roms.hw` -> `spiffs.hw` -> `standard-4m.hw` configurations. Addresses are sector-aligned where required.

| Region | Start | End (exclusive) | Size | Purpose |
|---|---:|---:|---:|---|
| rBoot loader sector | `0x000000` | `0x001000` | 4 KiB | Bootloader |
| rBoot config sector | `0x001000` | `0x002000` | 4 KiB | Boot selection/config |
| ROM slot 0 | `0x002000` | `0x0FA000` | `0xF8000` = 992 KiB | App partition `ota_0` |
| Gap | `0x0FA000` | `0x102000` | 32 KiB | Tail of first 1 MiB bank plus slot alignment |
| ROM slot 1 | `0x102000` | `0x1FA000` | `0xF8000` = 992 KiB | App partition `ota_1` |
| Gap | `0x1FA000` | `0x200000` | 24 KiB | End of second 1 MiB bank |
| SPIFFS 0 | `0x200000` | `0x280000` | 512 KiB | Filesystem for slot 0 |
| SPIFFS 1 | `0x280000` | `0x300000` | 512 KiB | Filesystem for slot 1 |
| Unassigned | `0x300000` | `0x3FA000` | `0xFA000` = 1016 KiB | Available only after project policy is set |
| Partition table | `0x3FA000` | `0x3FAC00` | `0xC00` = 3 KiB | Sming partition metadata |
| Alignment gap | `0x3FAC00` | `0x3FB000` | 1 KiB | Alignment before SDK data |
| RF calibration | `0x3FB000` | `0x3FC000` | 4 KiB | SDK RF calibration |
| PHY init | `0x3FC000` | `0x3FD000` | 4 KiB | SDK PHY data |
| SDK system parameters | `0x3FD000` | `0x400000` | 12 KiB | SDK settings |

The generated flash device config is 4 MiB, mode DIO, speed 40 MHz. `PARTITION_TABLE_OFFSET` is `0x3FA000` and the generated table length is `0xC00`.

## rBoot/linker implications

The official sample places the ROMs at `0x2000` and `0x102000`. Both have the same low 20-bit offset (`0x02000`), so Sming links one ROM image for reuse at either address (`RBOOT_TWO_ROMS=0` means one generated image, not one boot slot). Its partition config associates that `rom0.bin` with both app partitions. Each slot is 992 KiB.

Slot 1 is beyond the ESP8266's first 1 MiB mapped window, so rBoot big-flash support is required. The local Windows awk comparison incorrectly resolved `RBOOT_BIG_FLASH=0` for the hexadecimal second slot address; force `RBOOT_BIG_FLASH=1` in the build and verify the resulting rBoot build configuration before using images.

The earlier upstream default candidate `0x2000` / `0x202000` is **not** the Sming Basic_Ota layout. Do not use it for this project. The Sming layout itself is resolved, but no bootloader or application binaries were produced because Windows Application Control blocked Sming's `esptool2.exe` image helper. The physical flash remains unchanged.
