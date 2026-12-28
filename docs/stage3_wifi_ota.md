# Stage 3: Wi-Fi HTTP OTA with Automatic A/B Switching and SHA-256 Verification

## Architecture

The firmware updater was refactored into a shared transport-agnostic core (`FirmwareUpdater`) with two transport layers:

- `firmware/common/FirmwareUpdater.h` & `FirmwareUpdater.cpp`:
  - Runtime active-slot detection and inactive-slot selection via `rboot_get_config()`, `rboot_get_current_rom()`, and `Storage::findPartition("rom0"/"rom1")`.
  - Strict partition bounds check including 4-byte padding alignment (`((size + 3) & ~3) <= targetSize`) and explicit invariant `targetAddress != activeAddress`.
  - Pre-erase `esptool2 -boot2` header check (`0xEA 0x04` and `iromLength`) before erasing the first flash sector.
  - Chunked writes (`<= 512` bytes per `rboot_write_flash()` call) with software watchdog feeding and 30 s idle timeout.
  - Flash read-back SHA-256 verification over the exact received byte count plus `esptool2 -boot2` structure and XOR checksum validation.
  - Delayed reboot support via `SimpleTimer` so HTTP 200 JSON responses flush before restarting.
  - Exclusive `Source` lock (`None`, `Uart`, `Http`) preventing simultaneous UART and Wi-Fi updates.
- `firmware/common/UartUpdater.cpp`: thin fallback transport preserving binary protocol v1 (`uploader.py`).
- `firmware/common/OtaHttpServer.h` & `OtaHttpServer.cpp`:
  - Reads Wi-Fi credentials from gitignored `firmware/common/wifi_config.local.h` (`save=false` so credentials are not rewritten to SDK flash params).
  - Automatic Wi-Fi reconnection (5 s timer) and clean abort of in-flight HTTP OTA sessions on disconnect or TCP shutdown.
  - `GET /ota/status` (and `GET /`): reports active/target slot metadata, heap, readiness, integrity/auth mode.
  - `POST /ota/update`: streaming upload (`useDefaultBodyParsers = false`, per-connection `UploadContext`), requires `Content-Length` and 64-hex `X-Firmware-SHA256`; never accepts a destination flash address or slot from the client.
- `ota_uploader.py`: stdlib-only laptop uploader supporting `--status-only`, progress display, hash verification feedback, reboot polling, `--expect-sha256` (Test 3), and `--simulate-disconnect-after` (Test 4).

> **Security note:** SHA-256 verifies firmware integrity against accidental corruption only. It does **not** authenticate firmware origin. RSA-2048 signature verification is planned for a later stage.

## Built Firmware Images (with gitignored `wifi_config.local.h`)

| Image | Size | Slot Capacity Used | SHA-256 |
|---|---:|---:|---|
| `firmware/slot_a/out/Esp8266/debug/firmware/rom0.bin` (`100 ms` LED) | 320,352 bytes | 31.5% of 992 KiB | `CA6DF3AE043F31226963B3E79B9C84D462424C2A7B15BAE8CD47E964BF756D74` |
| `firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin` (`1000 ms` LED) | 320,352 bytes | 31.5% of 992 KiB | `95A64D912CE949AD10D1A213009321C563A632F0694C7977D06776CE5572E981` |

Build memory report (`slot_b` / `app_0.out`): `irom0_text` 290,683 bytes, Free RAM 52,568 bytes, Free IRAM 5,991 bytes. Both images fit within the verified `0xF8000` (992 KiB) slot size.

## Hardware Test Results (2026-12-28)

### Bootstrap (one-time UART update on `COM7`)
- Pre-bootstrap live `QUERY`: active Slot 0 (Slot A), inactive Slot 1 (Slot B) at `0x102000`.
- First two UART attempts aborted safely at 81% and 32% due to transient CH340 115200-baud CRC errors (`uploader.py` previously retried only timeouts, not `STATUS_BAD_REQUEST` on `CMD_DATA`). Active Slot 0 remained untouched.
- Updated `uploader.py` to retry `CMD_DATA` on transient status `1` (`STATUS_BAD_REQUEST`) with a 50 ms settle and input buffer flush.
- Bootstrap completed: read-back SHA-256 verified `95a64d912ce949ad10d1a213009321c563a632f0694c7977d06776ce5572e981`; post-reboot `QUERY` confirmed Slot 1 active.
- Boot log confirmed `Firmware image B (LED 1000 ms), active rBoot slot 1, flash address 0x102000`, automatic recovery from an initial Wi-Fi `AUTH_EXPIRE` disconnect, DHCP IP `10.195.138.76`, and `OTA HTTP server listening on port 80`.

### Wi-Fi OTA Tests (`10.195.138.76`, port `80`)

| Test | Scenario | Result | Key Evidence |
|---|---|---|---|
| Test 2 | Slot B (`1`) → Slot A (`0`) | **PASS** | ~135.5 KiB/s, SHA-256 `ca6df3ae...` verified, reboot confirmed Slot 0 / `'A'` (`100 ms`), free heap `46,848` B |
| Test 1 | Slot A (`0`) → Slot B (`1`) | **PASS** | ~186.8 KiB/s, SHA-256 `95a64d91...` verified, reboot confirmed Slot 1 / `'B'` (`1000 ms`), free heap `46,824` B |
| Test 3 | Incorrect SHA-256 header (`0000...`) | **PASS** | HTTP `422 verification_failed`, `rboot_updated: false`, Slot 1 stayed active |
| Test 4 | Interrupted upload (`16,384 / 320,352` B) | **PASS** | Aborted TCP mid-stream; immediate `/ota/status` showed Slot 1 unchanged, `ota_ready: true`, `updating: false`, free heap `46,832` B |
| Test 5 | Consecutive OTA (`B → A → B → A`) | **PASS** | All 3 transitions verified SHA-256 and reconnected to Wi-Fi; final state Slot 0 / `'A'` (`100 ms`), free heap `46,832` B |
| Fallback | Read-only UART `QUERY` on `COM7` | **PASS** | Reported active Slot 0, inactive Slot 1 at `0x102000`, capacity `1,015,808` bytes |

### Software-Only Tests
- `python tests/test_ota_host.py`: 10/10 passed against a local mock HTTP OTA server (covers A→B, B→A, wrong hash, interrupted transfer, consecutive updates, oversized `413`, busy `409`, non-`boot2` rejection, built image `-boot2` validation, and `uploader.py` CRC-16/CLI).

### Verification Limits
- Physical LED blinking (`100 ms` vs `1000 ms` on GPIO2) was confirmed in firmware/status output, not visually observed on the board.
- No full-chip erase, `esptool`, or ROM download mode was used.
- `firmware/common/wifi_config.local.h` is excluded by `.gitignore` and credentials are not recorded in docs.
- SHA-256 provides integrity checking only, not authenticity.

## Commands

```powershell
# Check live status
python ota_uploader.py <ESP_IP> --status-only

# Update wirelessly (ESP auto-selects inactive slot)
python ota_uploader.py <ESP_IP> firmware/slot_a/out/Esp8266/debug/firmware/rom0.bin
python ota_uploader.py <ESP_IP> firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin

# UART fallback (if Wi-Fi is unavailable)
python uploader.py --port COM7 --query-only
python uploader.py --port COM7 firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin
```
