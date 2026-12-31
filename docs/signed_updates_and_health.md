# Signed Wi-Fi updates and trial health

## Current implementation status

The source now requires an RSA-2048 PKCS#1 v1.5/SHA-256 signature for both HTTP OTA and the retained framed UART updater. The updater authenticates the manifest before opening a flash-write session, streams the image only to the runtime-discovered inactive partition, reads it back, checks its SHA-256 and ESP image structure, and stages the slot as `PENDING` only after all those checks pass.

The trial boot journal and rBoot source now represent `CONFIRMED`, `PENDING`, `FAILED`, and `ROLLED_BACK`. rBoot records each pending boot before entering the candidate. The application requires startup completion, required health callbacks, Wi-Fi when configured, a stable window, and ongoing progress before it writes `CONFIRMED`.

The source/build and host-test results are supplemented by the current hardware results in [security_test_report.md](security_test_report.md). Signed Wi-Fi OTA and signed restart-on-pending rollback passed in both directions. Static-constructor crash/hang hooks before `FirmwareHealth::begin()` remain unverified.

## Existing layout and generated build evidence

The generated `firmware/slot_a/out/Esp8266/debug/hwconfig.mk` lists:

| Region | Start | Size | End (exclusive) |
| --- | ---: | ---: | ---: |
| rBoot loader | `0x000000` | `0x001000` | `0x001000` |
| rBoot configuration | `0x001000` | `0x001000` | `0x002000` |
| Slot A / `rom0` | `0x002000` | `0x0F8000` (992 KiB) | `0x0FA000` |
| Slot B / `rom1` | `0x102000` | `0x0F8000` (992 KiB) | `0x1FA000` |
| SPIFFS 0 | `0x200000` | `0x080000` (512 KiB) | `0x280000` |
| SPIFFS 1 | `0x280000` | `0x080000` (512 KiB) | `0x300000` |
| Health journal sectors | `0x300000` | `0x002000` (8 KiB) | `0x302000` |
| Unassigned/reserved gap | `0x302000` | `0x0F8000` | `0x3FA000` |
| Partition table | `0x3FA000` | `0x000C00` (3 KiB) | `0x3FAC00` |
| Partition alignment gap | `0x3FAC00` | `0x000400` | `0x3FB000` |
| RF calibration | `0x3FB000` | `0x001000` | `0x3FC000` |
| PHY init | `0x3FC000` | `0x001000` | `0x3FD000` |
| SDK system parameters | `0x3FD000` | `0x003000` (12 KiB) | `0x400000` |

The generated linker maps for both variants place `irom0_0_seg` at `0x40202010`; the slot bases have the same low 20 bits (`0x02000`), which is how this 4 MiB rBoot arrangement maps the same linked IROM address in either slot. Slot A and Slot B are still built separately because the application label and LED interval differ. Final output sizes are 379,360 bytes for A and 379,376 bytes for B, well below 1,015,808 bytes each. The linker reports 32,720 bytes static/section RAM use and 49,200 bytes free at link time. Peak RSA verification stack/heap use has not been measured on hardware.

The freshly built rBoot binary is 3,152 bytes, within its 4 KiB loader sector. The generated partition table is 3,072 bytes at `0x3FA000`. Those are build outputs; this work did not inspect the live board or rewrite either region.

The health journal uses append-only 32-byte records in two 4 KiB sectors, sequence numbers, a CRC, and a small separately CRC-checked build-ID extension. When the current sector fills, the other sector is erased while the latest record remains in the current sector; the new record is then appended. The app and bootloader share the same journal header and state definitions. Do not change the sector addresses without rechecking the generated partition table and the actual 4 MiB device.

## Signed package format

`firmware_manifest.py` defines an exact 81-byte byte string. There is no JSON canonicalization ambiguity:

| Offset | Length | Value |
| ---: | ---: | --- |
| 0 | 8 | ASCII `ES12FWV1` |
| 8 | 1 | format version `1` |
| 9 | 16 | `ESP8266EX-4M`, zero padded |
| 25 | 16 | `RBOOT-AB-4M-V1`, zero padded |
| 41 | 4 | build ID, unsigned little-endian |
| 45 | 4 | image byte count, unsigned little-endian |
| 49 | 32 | SHA-256 of the exact `.bin` bytes |

The `.sig` file is exactly 256 bytes: RSASSA-PKCS1-v1_5/SHA-256 over the **81 manifest bytes**. The manifest digest is then checked against a read-back SHA-256 of the flashed inactive slot. No raw flash address or destination slot is signed or accepted from the laptop; the ESP discovers those from the running rBoot/Storage configuration.

The HTTP uploader sends the binary body plus `X-Firmware-Manifest` and `X-Firmware-Signature` as lowercase hex headers. The UART `CMD_BEGIN` v2 payload is the 81 manifest bytes followed by the 256 signature bytes. UART data packets and HTTP body chunks remain streamed; neither transport needs the whole firmware in ESP RAM.

## Key handling

`firmware/common/firmware_signing_public.pem` and the generated `FirmwarePublicKey.h` contain the public key. The private key stays in the gitignored `keys/` directory and is not linked into firmware or sent to the ESP.

For a local throwaway development key:

```powershell
cd C:\Users\Admin\OneDrive\Desktop\esp_security
python -m pip install cryptography
python scripts\generate_development_keys.py --allow-unencrypted-dev-key
```

The option explicitly creates an unencrypted **development-only** private PEM. Keep it out of source control and do not reuse it in production. Production should use an encrypted private key held in a signing service, HSM, or access-controlled offline workstation, with access logging and a recovery/rotation plan. Replacing the key means embedding its new public key in updater firmware and bootstrapping that trust change deliberately.

Sign a built slot image (each image can be installed into either slot in the verified A/B layout):

```powershell
python sign_firmware.py firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin `
  --private-key keys\dev_firmware_signing_private.pem --build-id 2026122401
```

This creates `rom0.manifest` and `rom0.sig` beside the image. Slot B uses `rom1.bin` and a different nonzero build ID. The host uploaders verify the package locally with the project public key before sending it; the ESP independently verifies it again.

Wi-Fi OTA command:

```powershell
python ota_uploader.py <ESP_IP> firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin
```

The UART uploader uses the same signed sidecars and protocol v2:

```powershell
python uploader.py firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin --port COM8
```

To use non-default sidecar names, pass `--manifest PATH --signature PATH` to either tool. The uploader refuses missing files, invalid signatures, digest/size mismatch, and incompatible image headers. It does not invoke esptool or switch into ROM download mode.

## Health and recovery behavior

- Only the inactive slot is written. A transfer timeout, disconnect, bad signature, digest mismatch, invalid image, or failed read-back never updates the rBoot selection.
- After read-back verification, the journal records `PENDING` with the old confirmed slot and build ID, then rBoot is selected to boot the candidate.
- rBoot appends a boot-attempt record before jumping to the pending app. The maximum is `FW_HEALTH_MAX_BOOT_ATTEMPTS` (3). Invalid images and exhausted attempts transition through `FAILED` to `ROLLED_BACK` and select the prior confirmed slot.
- Application startup starts a 120 second confirmation deadline. It requires `initializationComplete`, Wi-Fi (`OTA_HEALTH_REQUIRE_WIFI`, currently enabled), app progress within 30 seconds, 15 seconds stable execution, and each registered callback. The example apps register the HTTP OTA service readiness check and report progress on their LED timer. Other applications should register their own sensor/service/function checks and call `reportProgress()` only when meaningful work advances.
- A running app can call `reportUnhealthy(reason)` to immediately reject a pending trial. `evaluateHealth()` is also public for application-specific policies.
- A second update is rejected while health state is pending.

Append-only records make interrupted metadata writes detectable by CRC and sequence. A torn newest record is ignored, leaving an older valid record. The journal has finite flash endurance; records are small and append-only, but this is not a transactional storage system with hardware guarantees. A power failure during slot write leaves an unselected incomplete candidate. A power failure around `PENDING` selection is reconciled at boot. A power failure during confirmation either leaves the prior pending record or a complete newer confirmed record.

## Security and watchdog limits

The project uses the Mbed TLS headers and `libmbedtls.a` bundled in the existing ESP8266 SDK (version 2.2.1, as identified in that tree). It compiles and provides RSA-2048 verification here, but that bundled version is old; this work does not upgrade or claim it is a currently maintained upstream release. Before production use, update the crypto dependency through a reviewed Sming/ESP8266-compatible dependency change and rerun the full build, host tests, RAM/flash measurements, and hardware validation. Do not treat successful compilation as a maintenance/security endorsement.

SHA-256 verifies integrity; RSA signature verification authenticates a signer that controls the embedded public key. Neither proves that signed code is bug-free. There is no monotonic anti-downgrade counter, no key revocation protocol, no ESP32-like hardware secure-boot root, and no flash encryption. ESP8266 ROM serial download mode can bypass application-level signatures and rollback with sufficient physical access.

The boot counter detects failures that reset the chip. Application health checks cannot execute while the CPU is indefinitely blocked. A firmware that disables its watchdog and hangs forever cannot run software rollback. Timer-driven watchdog feeds do not prove that application work is healthy; the independent progress deadline only helps while the event loop still runs. Bugs not covered by callbacks can still pass the trial and become confirmed.

## Verification performed in this change

- Sming Slot A and Slot B builds succeeded; both contain the signature verifier and updated updater/health code.
- Host test suite uses a local mock HTTP device and the project's development signing key. It checks A→B/B→A upload flow, signed package rejection, interrupted upload, busy and oversized cases, and image structure.
- RSA host tests cover a valid signature, changed firmware, changed manifest, wrong signing key, missing/truncated signature, and wrong size/truncated image.
- The host tests do not execute the ESP C++ Mbed TLS verifier or measure RSA runtime RAM peak. The physical signed A/B, rollback, and health results are recorded in [security_test_report.md](security_test_report.md).

## Bootstrap and physical-device caveat

### Hardware work recorded on 2026-12-25

- COM7 identifies ESP8266EX, 4 MiB flash, flash ID `0x5E/0x4016`. The live rBoot config before the test selected Slot 1 (`0x102000`), with Slot 0 at `0x2000`. The live partition table matched the generated 3 KiB table byte-for-byte.
- The original backup remains at `backups\esp12f_flash_backup.bin`, 4,194,304 bytes, SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`. A second complete pre-test flash snapshot is `backups\esp12f_pre_stage5_full_backup.bin`, SHA-256 `051EFA6640DEA1291D0947EC38F121FE75E8CBAD63B5BCBDD66DD34A79EBC7B3`.
- A targeted write of the 3,152-byte new rBoot binary to `0x000000` verified, but the existing Slot 1 app then stopped answering protocol-v1 UART queries. The loader sector was restored byte-for-byte from the pre-test snapshot and verified. No config or partition-table write was made.
- Initial COM7 status showed legacy Slot 1/B active and Slot 0/A inactive. The signed Slot A image (379,360 bytes; SHA-256 `851BFE9429213E07C58DBD076BE8262D8CD0FC97D6C9A730DD7232725E9AF633`) was bootstrapped into Slot 0 with the existing legacy UART updater. Flash read-back matched. After the project Wi-Fi became available, the new app reported protocol v2, RSA authentication, and `CONFIRMED` health state in Slot 0.
- Signed Wi-Fi OTA A→B passed. The 379,376-byte Slot B image (SHA-256 `4F42F3F1C0036F0FB5A34C3D0837CC8FFC4EB65C5ED4745A9D7B2429C9C95035`) was uploaded to automatically selected inactive Slot 1 at `0x102000`. RSA verification and flash read-back SHA-256 passed; Slot 1 rebooted and reported `CONFIRMED`.
- Signed Wi-Fi OTA B→A passed. The 379,360-byte Slot A image was uploaded to automatically selected inactive Slot 0 at `0x002000`. RSA verification and flash read-back SHA-256 passed; Slot 0 rebooted and reported `CONFIRMED`.
- Final live status: Slot 0/A active at `0x002000`, 100 ms LED; Slot 1/B inactive at `0x102000`, 1000 ms LED; protocol v2; RSA-2048 PKCS#1 v1.5/SHA-256 authentication; health `CONFIRMED`; no pending trial. The original 4 MiB backup remains unchanged. No full-chip erase or unrelated-region write occurred during these OTA tests.
- The new rBoot binary was previously tested as a targeted loader-sector write, but it did not start the legacy app. That sector was restored and verified from the complete pre-test snapshot. The device still runs the restored Stage 4 loader. Signed restart-on-pending rollback passed in both directions with that loader, along with the application-level health tests listed in [security_test_report.md](security_test_report.md). Static-constructor crash/hang tests before `FirmwareHealth::begin()` remain unverified, and the status endpoint reports build ID zero despite signed package IDs. The current evidence does not support claiming that every crash or hang automatically rolls back.

### Current extended verification

The later signed hardware tests covered restart-on-trial rollback in both directions, no-confirm timeout, simulated Wi-Fi health failure, progress timeout, required-service failure, healthy confirmation, and RSA rejection probes. Exact outcomes and limitations are in [security_test_report.md](security_test_report.md). The normal signed Slot B image was restored and is currently confirmed. The explicit initialization-failure hook produced boot-attempt rollback rather than its expected runtime reason, so that specific hook is marked failed pending a serial boot trace.
