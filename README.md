# ESP8266 ESP-12F Stage 1: rBoot A/B

## Last recorded hardware test

- The prior hardware log identifies COM8 as an ESP8266EX with a 4 MiB flash (`0x5E4016`).
- The recorded original 4 MiB backup is at `backups\esp12f_flash_backup.bin`; its recorded SHA-256 is in [docs/hardware_test_log.md](docs/hardware_test_log.md). The Stage 2 writes did not touch it.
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

## Stage 3 Wi-Fi OTA update results

- Extracted shared `FirmwareUpdater` core from `UartUpdater.cpp` and added `OtaHttpServer` (`GET /ota/status`, streaming `POST /ota/update`) plus stdlib-only `ota_uploader.py`. Local Wi-Fi credentials live in gitignored `firmware/common/wifi_config.local.h`.
- Rebuilt Slot A and Slot B images (`320,352` bytes each; SHA-256 hashes recorded in [docs/stage3_wifi_ota.md](docs/stage3_wifi_ota.md)).
- One-time UART bootstrap on `COM7` installed Slot B (with a retry fix in `uploader.py` for transient CH340 CRC glitches).
- All 5 hardware Wi-Fi OTA tests passed on the ESP-12F (`10.195.138.76`, ~135–187 KiB/s): B→A, A→B, wrong SHA-256 rejected (`HTTP 422`), interrupted upload aborted cleanly (`ota_ready: true`), and 3 consecutive updates (`B→A→B→A`). Final state: **Slot 0 (Slot A)** active, UART fallback `QUERY` confirmed.
- SHA-256 verifies integrity only (no RSA signature authentication yet). Physical LED blinking was not visually observed.

## Stage 4 rollback implementation status

- Added a two-sector persistent health journal shared by the application and rBoot. rBoot records pending boot attempts before entering the application; the app confirms only after initialization, Wi-Fi, and stable-run checks.
- The updater stages `PENDING` only after image verification and blocks further updates until confirmation or rollback.
- The rBoot boot-attempt rollback was verified on COM8. The first Slot B image reset under watchdog; after adding periodic watchdog feeds, both rebuilt app variants booted and confirmed.
- Wi-Fi OTA updates passed both directions: Slot 1/B→Slot 0/A and Slot 0/A→Slot 1/B. Both transfers passed read-back SHA-256; final live OTA status reports Slot 1/B confirmed and ready. See [docs/firmware_rollback.md](docs/firmware_rollback.md).
- The original 4 MiB backup remains preserved. Physical LED blinking was not visually observed; serial reports the configured 100 ms and 1000 ms intervals.

## Stage 5 signed update and health source status

- Added an 81-byte canonical update manifest signed with RSA-2048 PKCS#1 v1.5/SHA-256. HTTP and framed UART protocol v2 both require the signature; neither accepts the old unsigned size/hash begin request.
- Added a development key-generation script, firmware signing script, local public key, and host-side verification in both upload tools. Private keys are ignored under `keys/`.
- Extended the shared rBoot/application health journal with build IDs and `FAILED`/`ROLLED_BACK`; added application progress and callback checks.
- Slot A and Slot B compile; all 25 host tests pass. On COM7, the Slot A bootstrap image was written into inactive Slot 0 and its read-back SHA-256 matched. After the project Wi-Fi became available, Slot A booted and was confirmed.
- A targeted new rBoot write verified but did not start the legacy app; that loader sector was restored from a complete pre-test snapshot and verified. No full-chip erase or partition-table write occurred.
- Signed Wi-Fi OTA passed in both directions on the ESP: A→B and B→A. Each transfer passed RSA-2048 signature verification and flash read-back SHA-256, and each target passed its trial health checks.
- Signed restart-on-trial rollback passed in both directions (three attempts, reason 1). Separate signed tests passed for no-confirm timeout (reason 3), required-service failure (reason 4), simulated Wi-Fi health failure (reason 5), and progress timeout (reason 6). A distinct init-failure hook fell back after three attempts with reason 1 instead of reason 4; it is recorded as a failed subtest.
- Final live state is confirmed normal Slot B (0x102000, 1000 ms LED); normal Slot A remains installed at 0x002000. The test image is no longer installed. The restored Stage 4 rBoot is in use; no rBoot write occurred during these current tests.
- The status reports `confirmed_build_id=0` despite the Slot B package manifest carrying build ID `539365924`; complete build-ID metadata persistence remains unverified with this loader. Static-constructor crash/hang hooks also remain untested.
- Crypto is the existing bundled Mbed TLS 2.2.1. It is old and has not been upgraded; production deployment needs a reviewed compatible dependency update and retest.

See [docs/security_test_report.md](docs/security_test_report.md) for the detailed hardware/simulation matrix and [docs/signed_updates_and_health.md](docs/signed_updates_and_health.md) for protocol and implementation details.
