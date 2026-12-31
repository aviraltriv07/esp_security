# ESP8266 update and rollback verification

This report separates physical ESP8266 results from host-side simulations. A normal, signed firmware is installed in both slots at the end of the recorded session.

## Results

| Feature | Status | Test method | Actual result |
| --- | --- | --- | --- |
| RSA-2048 authentication | PASSED ON HARDWARE | Valid signed OTA packages; untrusted RSA key; malformed signature; modified manifest; missing signature | Valid packages passed. Rejection probes returned HTTP 400 before flash writing; status stayed on the confirmed slot. |
| SHA-256 integrity verification | PASSED ON HARDWARE | ESP read-back verification after signed upload | Read-back SHA-256 passed for healthy and fault-injection images before activation. |
| Signed A→B OTA | PASSED ON HARDWARE | `ota_uploader.py` over Wi-Fi | Slot B at `0x102000` booted and became confirmed. |
| Signed B→A OTA | PASSED ON HARDWARE | `ota_uploader.py` over Wi-Fi | Slot A at `0x002000` booted and became confirmed. |
| Invalid signature rejection | PASSED ON HARDWARE | Zeroed signature and signature from an untrusted RSA-2048 key | `rsa_authentication_failed`; active slot unchanged. |
| Modified manifest rejection | PASSED ON HARDWARE | Changed a signed manifest byte while keeping the original signature | `rsa_authentication_failed`; active slot unchanged. |
| Missing signature rejection | PASSED ON HARDWARE | Omitted `X-Firmware-Signature` | `missing_or_invalid_signed_manifest`; active slot unchanged. |
| Modified firmware rejection | PASSED IN SIMULATION | Host manifest tests and local uploader package checks | Host detected image digest mismatch. It was not sent to hardware because a valid signed manifest starts an inactive-slot write before the final read-back detects changed body bytes. |
| Incorrect SHA-256 digest rejection | PASSED IN SIMULATION | Host signed-manifest tests | Mismatched digest rejected by the host model. A hardware probe would write the inactive slot before read-back rejection, so it was not run. |
| Truncated firmware rejection | PASSED IN SIMULATION | Host package and interrupted-transfer tests | Host model rejected truncation and kept its active slot. No deliberate partial hardware flash write was made. |
| Boot-attempt rollback A→B | PASSED ON HARDWARE | Signed restart-on-pending image in inactive Slot B | The image passed RSA and read-back SHA-256, restarted during the trial, reached 3 attempts, then Slot A returned confirmed; reason 1, `trial boot attempts exhausted`. |
| Boot-attempt rollback B→A | PASSED ON HARDWARE | Same signed restart-on-pending image in inactive Slot A | The image passed RSA and read-back SHA-256, reached 3 attempts, then Slot B returned confirmed; reason 1. |
| Never-confirm runtime rollback | PASSED ON HARDWARE | Signed test image withheld `reportHealthy()`; test confirmation timeout 20 s | Previous Slot A returned confirmed; reason 3, `application health timeout`. |
| Wi-Fi health rollback | PASSED ON HARDWARE (SIMULATED FAILURE) | Signed image withheld the application’s Wi-Fi health callback; timeout 20 s | Previous Slot A returned confirmed; reason 5, `Wi-Fi health check timeout`. The access point itself stayed available; this was not a real AP outage. |
| Progress timeout rollback | PASSED ON HARDWARE | Signed test image stopped periodic progress reports; test progress timeout 10 s | Previous Slot A returned confirmed; reason 6, `application progress timeout`. |
| Required-service rollback | PASSED ON HARDWARE | Signed test image forced the required-service callback to return false | Previous Slot A returned confirmed; reason 4, `trial application initialization failed`. |
| Explicit initialization-failure hook | FAILED AS A DISTINCT HEALTH TEST | Signed test image compiled with `HEALTH_TEST_INIT_FAILURE` | It reached 3 trial boots and rolled back with reason 1 instead of reason 4. This did not validate that hook’s runtime path. The separate required-service callback test did produce reason 4. |
| Stable firmware confirmation | PASSED ON HARDWARE | Healthy signed A/B uploads and final normal Slot B restoration | Normal firmware passed initialization, Wi-Fi, service/progress checks, and the stable window; status reported `confirmed`. |
| Persistent attempt counter and rollback reason | PASSED ON HARDWARE | Status checked after failed trial boots | Both directions recorded the failed slot and reason 1; application-triggered tests reported reasons 3, 4, 5, and 6. |
| Power-loss metadata recovery | PASSED IN SIMULATION | Host health-journal state model | Model tests covered interruption before slot selection and during journal append. No physical power interruption was attempted. |

## Current device state

- ESP8266EX on COM7, 4 MiB flash.
- Active: Slot B, `0x102000`, normal signed package `rom1.bin`, 1000 ms LED interval.
- Inactive: Slot A, `0x002000`, normal signed package `rom0.bin`, 100 ms LED interval.
- Health state: `confirmed`; pending slot: `255`; boot attempts: `0`.
- Signed package build ID for Slot B: `539365924`. The live status endpoint reports `confirmed_build_id=0`; build-ID persistence is therefore not verified with the currently installed restored Stage 4 rBoot loader, even though slot/state/reason handling passed.
- The restart-on-trial image is no longer installed. It remains as a local test artifact.
- Original flash backup remains 4,194,304 bytes with SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`.
- No full-chip erase, partition change, or rBoot write was performed during these tests.

## Security and recovery limits

The ESP application contains the RSA public key only. The development private key is ignored by Git and is not tracked. The signed 81-byte manifest binds the device target, flash-layout identifier, build ID, firmware size, and SHA-256 digest. The updater verifies the signature before opening the flash writer and verifies the inactive-slot read-back before selecting the candidate.

This is application-level protection. ESP8266 ROM serial download mode can still write flash directly and bypass the application signature checks. It is not hardware Secure Boot. The bundled Mbed TLS 2.2.1 dependency is old, and the build ID status mismatch above needs resolution before claiming complete persistent version metadata.

The failed `HEALTH_TEST_INIT_FAILURE` trial should be investigated with a serial boot log before treating that hook as validated. Do not infer that every firmware defect rolls back: a powered firmware that hangs while preventing watchdog progress, or a bug outside the registered health checks, may not be detected.
