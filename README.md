# ESP8266 ESP-12F Stage 1: rBoot A/B

## Last recorded hardware test

- The prior hardware log identifies COM8 as an ESP8266EX with a 4 MiB flash (`0x5E4016`).
- The recorded original 4 MiB backup is at `C:\Users\Admin\Documents\Codex\2026-12-24\do\outputs\esp12f_flash_backup.bin`; its recorded SHA-256 is in [docs/hardware_test_log.md](docs/hardware_test_log.md). The Stage 2 writes did not touch it.
- Sming 6.2.0 built the rBoot loader with big-flash support. The boot log confirms rBoot found both slots and the final config readback confirms slot 0 at `0x2000`, slot 1 at `0x102000`.
- Final Stage 1 Slot A and Slot B images were 243,936 bytes each. Serial-confirmed A-to-B and B-to-A switches passed; the last recorded rBoot readback selected Slot A (slot 0). This is historical, not a live check.
- No full-chip erase was run. The targeted writes and recovery instructions are recorded in [docs/hardware_test_log.md](docs/hardware_test_log.md).

The LED firmware uses GPIO2, a 100 ms interval in A and 1000 ms in B, and disables Sming's default softAP. The serial logs prove both apps start and report their slots. The LED itself cannot be sensed through COM8, so physical LED visibility and polarity still need a visual check on the connected board.

See [docs/flash_layout.md](docs/flash_layout.md) for the verified map and [docs/led_test.md](docs/led_test.md) for the temporary switch command and implementation limits.

## Stage 2 hardware update results

- Both updater-enabled application images have now built locally; sizes and SHA-256 values are recorded in [docs/stage2_uart_update.md](docs/stage2_uart_update.md).
- COM7 was confirmed as the ESP8266EX with 4 MiB flash. The one-time ROM bootstrap installed Slot A at `0x2000`; readback SHA-256 matched the built image, then the rBoot config selected Slot A.
- The custom UART updater passed both Slot A→B and Slot B→A tests, including firmware readback SHA-256 verification and reboot QUERY confirmation. The board is currently on Slot A.
- No full-flash erase was run. The bootloader, partition table, unrelated regions and recorded backup were not targeted. LED intervals differ in the firmware, but visual LED operation was not independently observed.
