# Build and hardware test status

## Verified

- COM8 reports ESP8266EX, flash manufacturer/device `0x5E/0x4016`, 4 MiB, 26 MHz crystal.
- Original backup is 4,194,304 bytes with SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`.
- Final rBoot image is 1,968 bytes and logs Big flash mode.
- rBoot log finds `rom0` at `0x2000` and `rom1` at `0x102000`; final config readback shows count 2 and current slot 0.
- Final A/B images are 243,936 bytes. Esptool reported `Hash of data verified` on the writes.
- Serial booted A, switched to B, and switched back to A. Both firmware labels and slot addresses were printed. No final exception was observed.
- rBoot config sector, partition table and PHY init data were written where required. The RF calibration and SDK system-parameter regions were not overwritten.
- No full-chip erase was performed.

## LED observation

Slot A source configures GPIO2 at 100 ms; Slot B configures GPIO2 at 1000 ms. GPIO2 is often active-low on dev boards. COM8 cannot confirm visible LED light or board wiring, so visual LED behavior remains to be confirmed on the physical board.

## Temporary test boundary

The serial `switch` command only selects the other already-installed ROM with the official rBoot API and restarts. No UART firmware updater, SHA-256 update verification, RSA signature code or Wi-Fi OTA was implemented.

See `hardware_test_log.md` for commands, logs and recovery.
