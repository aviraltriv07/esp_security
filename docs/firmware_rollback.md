# Firmware health confirmation and rollback

## Code-inspection findings

- rBoot v1.5 reads `current_rom`, validates the selected image, and has an existing fallback only when an image fails its boot image/checksum validation. It does not count crashes after a structurally valid image starts, and it has no application health-confirmation protocol.
- The existing OTA core verifies the candidate image before selection. Its previous `activate()` only changed rBoot's selected slot. The health journal is now staged between verification and that selection.
- rBoot has optional temporary ROM selection through RTC APIs, but this is a one-boot selection feature; it does not provide persistent trial state, boot-attempt counts, health confirmation or rollback.
- The generated 4 MiB layout has unassigned space from `0x300000` to `0x3FA000`. The health journal uses two 4 KiB sectors at `0x300000` and `0x301000`; both are outside the app slots, SPIFFS, partition table, and SDK reserved areas.

## Persistent journal

`deps/Sming/Sming/Components/rboot/rboot/appcode/firmware_health_journal.h` defines the on-flash C/C++ record shared by rBoot and the application. Each record is 32 bytes and contains:

- Magic, schema version, monotonically increasing sequence and CRC-32.
- `CONFIRMED` or `PENDING` state.
- Previous confirmed slot, pending slot, and boot-attempt count.
- Last failed slot and a reason code (`attempt limit`, `invalid image`, `health timeout`, `initialization`, or `Wi-Fi timeout`).

The record limit is `FW_HEALTH_MAX_BOOT_ATTEMPTS` (default 3) in the shared header. `OTA_HEALTH_CONFIRM_TIMEOUT_MS` defaults to 120 seconds and `OTA_HEALTH_STABILITY_MS` to 15 seconds in `FirmwareHealth.cpp`.

Records append to erased 32-byte cells. When a sector fills, the other journal sector is erased and receives the next record while the previous valid record remains in the first sector. A record is accepted only if its CRC and fields validate. A torn write therefore leaves the previous valid record available. The journal does not touch application or SDK regions.

## State transitions

1. At application startup, `FirmwareHealth::begin()` initializes a confirmed record if both journal sectors are blank. A non-blank journal with no valid record fails closed: OTA updates are disabled.
2. After a complete update passes read-back SHA-256 and ESP8266 image validation, `FirmwareUpdater::activate()` writes `PENDING(confirmed, candidate)` before changing rBoot's selected slot.
3. rBoot scans the journal before `check_image()` and before returning to application code. If the selected image is pending, rBoot appends the next attempt number first. It enters no more than three pending boots. An invalid pending image, exhausted attempt limit, or journal read error selects the other/confirmed slot. A power loss after `PENDING` but before changing rBoot selection cancels the unstarted trial and keeps the confirmed slot.
4. The trial application starts its 120-second timer after its initialization path completes. It requires Wi-Fi `onStationGotIP`, then 15 continuous seconds of stable connectivity. `FirmwareHealth::confirmFirmware()` persists the candidate as `CONFIRMED`; only then can another update begin.
5. A Wi-Fi health timeout or explicit initialization failure records a reason, selects the old confirmed slot and restarts. Repeated crashes before application `init()` are counted by rBoot and roll back before another application transfer.

An interrupted transfer never creates pending state and never changes rBoot selection. SHA-256 verifies integrity only, not firmware origin.

## Watchdog limits

The trial app enables the Sming and SDK watchdogs at the start of its application initialization. A watchdog reset returns to rBoot, which has already persisted the previous attempt before entering the trial. rBoot's count is the pre-application guard; application timers provide Wi-Fi and stable-run health checks after initialization.

If an image hangs before application initialization, this design relies on the ESP8266 watchdog/SDK reset behavior to return control to rBoot. No watchdog reset or rollback behavior has been physically tested in this pass. A reset that never occurs cannot be counted; the bootloader cannot recover from a powered, permanently wedged chip without an external reset.

## Power-loss notes

- During transfer or SHA-256: rBoot still selects the confirmed image; incomplete data stays in the inactive partition.
- During `PENDING` append: CRC validation leaves the earlier confirmed record intact unless the new record completed and validates.
- After `PENDING` and before rBoot selection: rBoot cancels the trial and keeps the old confirmed selection.
- During boot-attempt append: rBoot does not enter the pending image unless the increment record verifies. It switches to the other slot if the journal write fails.
- During confirmation: the previous pending record remains valid until the confirmation record is fully written and validated. A reset retries the candidate subject to the persisted boot limit.
- During rollback: rBoot writes the old selection after recording the failure. If power is lost between these operations, a confirmed journal record forces rBoot back to the confirmed slot on the next boot.

Two-sector logging limits erases and preserves a valid record across sector rotation. A simultaneous loss/corruption of both journal sectors is not recoverable from journal metadata alone; the original 4 MiB serial backup remains the manual recovery path.

## Changed sources

- `firmware/common/FirmwareHealth.h` and `FirmwareHealth.cpp`: journal, startup trial state, watchdog setup, timeout, stable Wi-Fi check, and confirmation API.
- `firmware/common/FirmwareUpdater.cpp`: blocks updates while health state is unavailable or pending; stages pending state before selecting the candidate.
- `firmware/common/OtaHttpServer.cpp`: reports trial state and feeds Wi-Fi connect/disconnect health events.
- `firmware/slot_a/app/application.cpp` and `firmware/slot_b/app/application.cpp`: initialize health management before update services.
- `firmware/common/HealthFaultInjection.cpp`: compile-time only pre-init crash/hang injection for isolated test images.
- `deps/Sming/Sming/Components/rboot/rboot/appcode/firmware_health_journal.h`: bootloader/application record layout.
- `deps/Sming/Sming/Components/rboot/rboot/rboot.c`: persists pending boot attempts before application entry and rolls back invalid or exhausted trials.
- `deps/Sming/Sming/Components/rboot/rboot/Makefile`: adds the shared record header include path for the rBoot sub-build.
- `tests/test_firmware_health.py`: host model tests for the journal and state transitions.

## Verification status and limits

- Host-side health model: 7 tests passed. Existing OTA host tests: 10 tests passed.
- Earlier Wi-Fi OTA A/B, SHA mismatch and interrupted-transfer results are recorded in `docs/stage3_wifi_ota.md`; those tests predate this rollback integration.
- Sming built with the installed PlatformIO Xtensa toolchain by setting `XTENSA_TOOLS_ROOT` to `C:\Users\Admin\.platformio\packages\toolchain-xtensa\bin`. The missing `C:\tools\esp-quick-toolchain` was not reinstalled.
- The Windows awk arithmetic issue in `Components/rboot/component.mk` was corrected by converting the configured hexadecimal addresses with shell `printf`. Sming now reports `RBOOT_BIG_FLASH=1`, `RBOOT_ROM0_ADDR=0x00002000`, and `RBOOT_ROM1_ADDR=0x00102000`.
- Original build outputs: Slot A and Slot B were each 324,896 bytes; `rboot.bin` was 3,152 bytes. After the hardware trace showed watchdog resets, `FirmwareHealth.cpp` was updated to feed the SDK and ESP8266 watchdogs every second. Both apps rebuilt successfully; updated Slot A `rom0.bin` is 325,056 bytes (SHA-256 `B9E9654948D18447DA4FF3081FAA5400CA4930802D913FC39A57D22230590408`), updated Slot B `rom1.bin` is 325,056 bytes (SHA-256 `3EA030E779DB14EEDA91E31EF36B5BD227D47D75E5B06ADA7AB8C51B93060BB0`), and rBoot remains 3,152 bytes (SHA-256 `97B944A7EA2CF07A6B730DEA900FAA29C2E324F79B60F40FD92A0885A0616516`). All fit their allocations.
- Generated partition configuration confirms Slot 0 `0x002000–0x0FFFFF`, Slot 1 `0x102000–0x1FFFFF`, SPIFFS `0x200000–0x2FFFFF`, journal sectors `0x300000` and `0x301000`, partition table at `0x3FA000`, and SDK reserved regions at `0x3FB000–0x3FFFFF`.
- Read-only COM8 preflight identified ESP8266EX with 4 MiB flash. The device rBoot config contained `current_rom=0`, `count=2`, and ROM addresses `0x2000` and `0x102000`. The physical partition table matched the generated layout. Both journal sectors were erased before the bootstrap.
- With explicit user approval, COM8 targeted writes installed `rboot.bin` at `0x000000`, Slot B `rom1.bin` at `0x102000`, a pending Slot 0→Slot 1 journal record at `0x300000`, and a config-sector copy at `0x001000` changing only `current_rom` from 0 to 1. esptool verified the data hashes. No full-chip erase occurred; Slot 0 and unrelated regions were not written.
- After reset, the rBoot journal recorded three pending Slot 1 boot attempts, then a valid `CONFIRMED` Slot 0 record with failure reason `BOOT_ATTEMPTS`. The device returned to Slot 0; a read-only updater query confirmed Slot 0 active and Slot 1 inactive. This verifies the bootloader’s attempt counting and fallback path on hardware.
- A serial capture showed Slot B reached application `init()`, printed its label and updater status, connected to Wi-Fi, then reset with `rst cause:4` / `wdt reset` before its health confirmation. The same sequence repeated three times; rBoot then restored Slot 0. This points to the app enabling watchdogs without periodically feeding them. `FirmwareHealth.cpp` now uses a one-second timer to call Sming `WDT.alive()` and `wdt_feed()`. Both images rebuilt with this change, but the revised Slot B image has not been flashed or hardware-verified. The original Slot B LED interval and successful A→B trial are still unverified.

## Build and hardware test plan

After the user approves a targeted Slot 1 application write, install the revised Slot B image and re-arm its pending trial with the approved journal/config sectors. Confirm health and the 1000 ms LED pattern. Once Slot B confirms, use its updater to write the revised Slot A image into the inactive slot, then verify the reverse transition and 100 ms LED pattern. Later fault tests should cover pre-init crash, watchdog hang, post-init non-confirmation, and Wi-Fi health timeout.

The application sources include isolated fault hooks for those test images: `HEALTH_TEST_CRASH_PRE_INIT`, `HEALTH_TEST_HANG_PRE_INIT`, `HEALTH_TEST_INIT_FAILURE`, `HEALTH_TEST_NEVER_CONFIRM`, and `HEALTH_TEST_WIFI_UNAVAILABLE`. The later Stage 5 run also added progress-stall and required-service fault macros. The previous sentence saying no fault image had been run is historical and is superseded by the current signed test report linked below. Static-constructor crash/hang hooks remain untested on hardware.

The original 4 MiB backup remains at `backups\esp12f_flash_backup.bin` (SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`).

## Latest hardware trial update

- After the first trial exposed the watchdog reset, a one-second `WDT.alive()` and `wdt_feed()` timer was added to `FirmwareHealth.cpp`; Slot A and Slot B both rebuilt successfully.
- The revised 325,056-byte Slot B image (SHA-256 `3EA030E779DB14EEDA91E31EF36B5BD227D47D75E5B06ADA7AB8C51B93060BB0`) was written to inactive Slot 1. A serial capture shows it connected to Wi-Fi and printed `Firmware health checks passed; slot 1 is CONFIRMED.`
- Read-back journal sequence 3 is valid `CONFIRMED` for Slot 1. A subsequent read-only UART query reported Slot 1 active and Slot 0 inactive. Serial reports the 1000 ms LED setting; the physical blink was not visually observed.
- At the time of this initial trial update, revised Slot A was built but not installed; the later Wi-Fi OTA round-trip below supersedes that state.

## Earlier Wi-Fi OTA round-trip (historical; later signed tests are below)

- `ota_uploader.py` successfully uploaded revised Slot A over Wi-Fi from Slot 1 to automatically selected inactive Slot 0. Read-back SHA-256 passed; Slot 0 booted as image A and `/ota/status` later returned `ota_ready=true` after health confirmation.
- The same uploader then transferred revised Slot B from Slot 0 to inactive Slot 1. Read-back SHA-256 passed; Slot 1 booted as image B and became health-confirmed.
- Final `/ota/status` reports active Slot 1, confirmed Slot 1, no pending slot, zero boot attempts, `ota_ready=true`, and LED interval 1000 ms. Slot A reports 100 ms after the first transition. The physical LED was not visually observed.
- The live network endpoint is `10.195.138.76:80`; both OTA uploads completed without ROM download mode. SHA-256 is integrity checking only, not firmware authentication.

## Earlier corrected trial-failure test

- The earlier `HEALTH_TEST_NEVER_CONFIRM` test stayed alive and invoked the application timeout rollback. It did not test rBoot's boot-attempt recovery. It also exposed that `ota_uploader.py` called any newly active slot “CONFIRMED” before checking its health state.
- The corrected test hook is `firmware/common/TrialFailureTest.cpp`, compiled only with `HEALTH_TEST_RESTART_DURING_TRIAL`. It restarts only when the health journal marks the running image as pending. rBoot persists each attempt and selects the previously confirmed slot after three failed trial boots.
- `ota_uploader.py` now waits for `firmware_state=confirmed` and `ota_ready=true`. If the old slot comes back with the attempted slot recorded as failed, it prints an explicit `OTA FAILED` message and the rollback reason.
- Hardware test: from confirmed Slot 1, the uploader wrote 325,648 bytes to inactive Slot 0 and read-back SHA-256 passed (`5F1E697BE1AB89CF9571E5A9B111FE1475BE73F3A06058657A979865BC71F0D5`). The test app restarted during trial. The uploader reported “trial boot attempts exhausted”; a later status query showed Slot 1 active/confirmed, Slot 0 as `last_failed_slot`, and `ota_ready=true`.
- Reverse hardware test: a normal Slot A image was installed and confirmed in Slot 0, then the same false image trial-booted in Slot 1. rBoot again reported exhausted attempts and restored Slot 0. Final status is Slot 0 active/confirmed, `last_failed_slot=1`, and `ota_ready=true`.
- Both normal Slot A and Slot B variants rebuilt with the shared test hook disabled. `scripts/build_false_firmware.sh` saves the test binary, build config, and link map, then restores the normal Slot A build output. The standalone build notes are in `firmware/tests/rollback/README.md`.
- The uploader failure message was observed in the Windows terminal. No serial-monitor capture was made during this latest test. SHA-256 remains an integrity check, not firmware authentication.

## Current signed Stage 5 fault tests

The later run tested signed restart-on-pending rollback in both slot directions, plus no-confirm timeout, simulated Wi-Fi health failure, progress timeout, required-service failure, and healthy confirmation. It restored normal Slot B and reports the separate init-failure-hook anomaly. See [security_test_report.md](security_test_report.md) for exact images, reasons, statuses, key checks, and remaining limitations.
