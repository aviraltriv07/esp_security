# Stage 2 application UART updater

## State

The Stage 2 implementation is present in source, and both updater-enabled application images have been rebuilt successfully from the local project:

| Image | Size | SHA-256 |
|---|---:|---|
| Slot A `firmware/slot_a/out/Esp8266/debug/firmware/rom0.bin` | 249,344 bytes | `5EFB5A2AD65A52A7C36232778479299AA4A06A4F8829E0EDF0A0F247E18BB90D` |
| Slot B `firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin` | 249,344 bytes | `4F485551C1CEABC173A5C55B2D67B217A9523B0D5DEBEAAA88624B33B05525FA` |

The build compiled `UartUpdater.cpp` in both images and generated the Sming `-boot2` images. A host-side parser simulation confirmed both image wrappers, four RAM segments, and ESP checksums. Host checks also passed for uploader CLI startup, the CRC-16/CCITT-FALSE known vector, request encoding, and parsing a simulated QUERY response. These are build/simulation checks only, not hardware verification.

The firmware response CRC length was corrected, the undefined image-size guard was replaced with the runtime partition-size bound, and the distinct LED intervals were restored (100 ms for A, 1000 ms for B). The uploader now sets DTR/RTS before opening a port and auto-probes USB serial ports rather than Bluetooth ports.

Live preflight on COM7 identified ESP8266EX, 26 MHz crystal, flash ID `0x5E/0x4016`, and 4 MiB capacity. The 3 KiB partition-table read at `0x3FA000` matched the generated table byte-for-byte (SHA-256 `700981EBF5D994574FC9ED92C7D451E23F412F4922C7C6F58B653DE3066BD7F8`), confirming both 992 KiB slot boundaries. The rBoot config initially selected Slot B; after bootstrap and both UART updates, final live QUERY and config readback select Slot A.

## Completed hardware tests

- Bootstrap: esptool v3.0 wrote the 249,344-byte Slot A `-boot2` image to `0x002000`. Esptool reported `Hash of data verified`; an exact 249,344-byte flash readback matched SHA-256 `5EFB5A2AD65A52A7C36232778479299AA4A06A4F8829E0EDF0A0F247E18BB90D`.
- rBoot selection: the config-sector copy differed from the live sector only at byte `0x03` (`current_rom` 1→0). The 4 KiB write/readback matched SHA-256 `5F91BE005D94A55C5B35B96A4D750B43DDFE28A1A98F32C61EEF3FCFA3F1A145`.
- Bootstrap QUERY: `Connected on COM7; active Slot 0, inactive Slot 1`; inactive base `0x102000`.
- A→B: Slot B image readback SHA-256 matched `4F485551C1CEABC173A5C55B2D67B217A9523B0D5DEBEAAA88624B33B05525FA`; post-reboot QUERY confirmed Slot 1 active. Direct rBoot readback showed `current_rom=1`. The first uploader confirmation string mistakenly labeled the inactive base as the active address; a follow-up QUERY/config read confirmed the actual active Slot 1 at `0x102000`, and the display message was corrected before the reverse test.
- B→A: Slot A image readback SHA-256 matched `5EFB5A2AD65A52A7C36232778479299AA4A06A4F8829E0EDF0A0F247E18BB90D`; post-reboot QUERY confirmed Slot 0 active. Final rBoot readback showed `current_rom=0`, `count=2`, `rom0=0x2000`, and `rom1=0x102000`; config SHA-256 `5F91BE005D94A55C5B35B96A4D750B43DDFE28A1A98F32C61EEF3FCFA3F1A145`.
- No full-chip erase was run. Bootstrap targeted only Slot A's image sectors and the 4 KiB rBoot config sector; subsequent transfers used the embedded updater and automatically selected the inactive slot. The bootloader, partition table, SPIFFS, RF/PHY/system regions and recorded backup were not targeted. Slot A/B LED intervals are 100/1000 ms in firmware, but physical blinking was not visually verified.

## Files changed for Stage 2

- `firmware/common/UartUpdater.h` and `firmware/common/UartUpdater.cpp`: shared binary protocol, slot discovery, bounded rBoot writes, read-back SHA-256, ESP8266 rBoot image validation, and activation.
- `firmware/slot_a/component.mk` and `firmware/slot_b/component.mk`: include the shared updater source and Sming crypto component.
- `firmware/slot_a/app/application.cpp` and `firmware/slot_b/app/application.cpp`: start the updater and preserve distinct LED test intervals (100 ms for A, 1000 ms for B).
- `uploader.py`: Windows host uploader using pyserial; finds or accepts a serial port, queries slots, transfers, verifies, activates, reconnects and confirms the new active slot.

The updater uses the current rBoot configuration and Sming's runtime `Storage::findPartition("rom0"/"rom1")` results. It rejects a mismatch between the rBoot ROM address and the corresponding application partition. It never accepts a flash address from the PC.

## UART protocol v1

Both request and reply frames are binary on the existing 115200 baud UART. The application emits its human-readable boot banner before enabling the updater; during transfer it emits framed responses only. The laptop scans for response magic, so the initial banner does not become firmware data.

Frame layout (multi-byte integers are little-endian):

| Bytes | Meaning |
|---|---|
| 0–1 | Request magic `A5 5A`; reply magic `5A A5` |
| 2 | Command; reply sets bit 7 |
| 3–4 | Sequence number |
| 5–6 | Payload length |
| 7… | Payload; reply payload starts with a status byte |
| last 2 | CRC-16/CCITT-FALSE over command through payload |

Commands are `QUERY=1`, `BEGIN=2`, `DATA=3`, `VERIFY=4`, `ACTIVATE=5`.

- `QUERY`: no payload. Reply reports active slot, inactive slot, inactive partition address and partition size. Address information is informational; the PC never sends an address back.
- `BEGIN`: image byte count (`u32`) and expected SHA-256 (32 bytes). ESP derives the inactive slot and initializes rBoot's writer at that partition's start. It rejects oversized images.
- `DATA`: image offset (`u32`) followed by 1–512 bytes. Offsets must be sequential. Sequence/offset/length duplicates are ACKed without writing twice. Other gaps are NACKed. An idle transfer expires after 30 seconds.
- `VERIFY`: no payload. ESP finishes rBoot's 4-byte-aligned final write, hashes the exact received file length back from flash in 256-byte reads, compares SHA-256, then validates the Sming `-boot2` image wrapper, segment bounds and ESP image checksum. Only a fully verified image can be activated.
- `ACTIVATE`: no payload. ESP calls `rboot_set_current_rom()` for the derived inactive slot, ACKs and restarts.

SHA-256 detects accidental corruption and confirms read-back integrity. It does not authenticate who made the firmware.

## Flash write boundary

For each transfer, the only writable logical partition is the inactive `rom0` or `rom1` application partition discovered at runtime. The current generated partition table gives each slot 992 KiB. rBoot's write API erases sectors as data arrives; the final partial word is padded by rBoot. The firmware size and four-byte rounding are checked against the discovered partition size before any data is written. The active app slot, rBoot (`0x000000`), rBoot configuration (`0x001000`), SPIFFS (`0x200000` and `0x280000`), partition table (`0x3FA000`), RF calibration, PHY init and SDK parameters are outside the selected inactive slot and are not targeted.

The live rBoot config selects Slot B, so the bootstrap image is Slot A at `rom0` / `0x002000`. After successful image readback, change only rBoot `current_rom` at flash offset `0x1003` from `0x01` to `0x00`; preserve the rest of the 4 KiB config sector, including mode, count, both ROM addresses and unrelated bytes. The prepared config-sector copy differs at that one byte and has SHA-256 `5F91BE005D94A55C5B35B96A4D750B43DDFE28A1A98F32C61EEF3FCFA3F1A145`. The updater learns addresses from rBoot and Sming partition metadata, not from a PC-supplied address.

## Commands after a successful build

Build both app-link variants from the MSYS shell. These settings match the local PlatformIO Xtensa toolchain used for the successful build:

```bash
export SMING_HOME=/c/Users/Admin/OneDrive/Desktop/esp_security/deps/Sming/Sming
export ESP_HOME=/c/Users/Admin/.platformio/packages/toolchain-xtensa
export PYTHON=/e/anaconda3/python.exe
TOOL=/c/Users/Admin/.platformio/packages/toolchain-xtensa/bin
for slot in slot_a slot_b; do
  make -C "firmware/$slot" \
    USER_CFLAGS=-I/c/Users/Admin/.platformio/packages/toolchain-xtensa/include \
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
```

`python uploader.py --port COM7 --query-only` queries the running application without uploading. The updater chooses the inactive slot; no flash address is supplied by the host. For A→B, send the Slot B image:

```powershell
python uploader.py --port COM7 firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin
```

For B→A, send the Slot A image:

```powershell
python uploader.py --port COM7 firmware/slot_a/out/Esp8266/debug/firmware/rom0.bin
```

The script also accepts `python uploader.py <firmware.bin>` to probe serial ports automatically. Install its dependency with `python -m pip install pyserial` if needed. These are application protocol commands; the script does not call esptool, manipulate boot pins, or enter ROM download mode.

## Recovery

The original 4 MiB backup remains outside the build directory at `C:\Users\Admin\Documents\Codex\2026-12-24\do\outputs\esp12f_flash_backup.bin` with SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`. The full restore command is recorded in `docs/hardware_test_log.md`. It is a recovery-only ROM downloader operation and writes the full backup; the Stage 2 uploader never runs it.

## Verification limits

The Stage 2 bootstrap and both UART slot-switch directions were verified on hardware through flash readback SHA-256, protocol QUERY and rBoot config readback. The configured 100 ms/1000 ms LED intervals distinguish A and B in firmware, but physical LED visibility/polarity was not visually checked. SHA-256 verifies integrity, not firmware authenticity.
