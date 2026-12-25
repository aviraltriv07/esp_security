# ESP-12F Stage 1 hardware test log

## Pre-flash checks

- `esptool.py v3.0`, COM8, read-only probes: chip ESP8266EX; chip ID `0x00CB5788`; flash manufacturer `0x5E`, device `0x4016`; capacity 4 MiB; crystal 26 MHz.
- Backup: `C:\Users\Admin\Documents\Codex\2026-12-24\do\outputs\esp12f_flash_backup.bin`; length 4,194,304 bytes; SHA-256 `5123434C4C358A01F1A0DB1DA295AB514AF16003E334875FE7911D91F8017244`.
- Generated `partitions.bin` contains the 4 MiB flash descriptor, app slot 0 at `0x2000` size `0xF8000`, app slot 1 at `0x102000` size `0xF8000`, SPIFFS areas, and SDK reserved areas.
- Final bootloader: 1,968 bytes, includes big-flash support and partition scanning.
- Final images: A 243,936 bytes at `0x2000`; B 243,936 bytes at `0x102000`. Both end within their slot, before sector padding.
- rBoot config is a mutable structure at `0x1000`, not a separate compiled file. The initial write put `blank.bin` (4 KiB of `0xFF`) there so rBoot would initialize from the partition table. `esp_init_data_default.bin` (128 bytes) was written at `0x3FC000` as the configured `phy_init` file.
- Final config readback after testing: magic `0xE1`, version 1, current slot 0, count 2, addresses `0x00002000` and `0x00102000`.

## Writes executed

All writes used esptool with `--chip esp8266 --port COM8 --baud 115200 --before default_reset --after hard_reset`. Flash parameters were `--flash_mode dio --flash_freq 40m --flash_size 4MB`. No `erase_flash` command was run; esptool erased only sectors required by each write.

1. Initial targeted provisioning command (the A/B binaries at those paths were 71,888 bytes at this point):

```powershell
& $Python $Esptool --chip esp8266 --port COM8 --baud 115200 --before default_reset --after hard_reset write_flash `
  --flash_mode dio --flash_freq 40m --flash_size 4MB `
  0x000000 'C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\samples\Basic_Ota\out\Esp8266\debug\firmware\rboot.bin' `
  0x001000 'C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\Sming\Components\Storage\blank.bin' `
  0x002000 'C:\Users\Admin\OneDrive\Desktop\esp_security\firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin' `
  0x102000 'C:\Users\Admin\OneDrive\Desktop\esp_security\firmware\slot_b\out\Esp8266\debug\firmware\rom1.bin' `
  0x3FA000 'C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\samples\Basic_Ota\out\Esp8266\debug\firmware\partitions.bin' `
  0x3FC000 'C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\Sming\Arch\Esp8266\Components\esp8266\sdk\bin\esp_init_data_default.bin'
```

Esptool reported `Hash of data verified` for all six images.

2. Startup diagnostics temporarily replaced only Slot A at `0x2000`: first a 69,248-byte minimal LED app, then the 342,544-byte unmodified Basic_Ota app. These were controlled comparisons; Slot B and the rest of flash were untouched. The minimal no-network app raised an illegal-instruction exception in `set_pll()`; the stock Basic_Ota app booted normally.

3. The two LED apps were rebuilt with the normal Sming startup path, `DISABLE_NETWORK=0`, `DISABLE_WIFI=0`, and the default softAP explicitly disabled. The final images were then written with:

```powershell
& $Python $Esptool --chip esp8266 --port COM8 --baud 115200 --before default_reset --after hard_reset write_flash `
  --flash_mode dio --flash_freq 40m --flash_size 4MB `
  0x002000 'C:\Users\Admin\OneDrive\Desktop\esp_security\firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin' `
  0x102000 'C:\Users\Admin\OneDrive\Desktop\esp_security\firmware\slot_b\out\Esp8266\debug\firmware\rom1.bin'
```

Esptool reported `Hash of data verified` for both final images. The board was left on Slot A.

## Serial test results

At 115200 baud, final Slot A printed:

```text
LED test image A, active rBoot slot 0, flash address 0x2000, next update target slot 1
Temporary test command: type switch and press Enter to select the other slot.
```

After sending `switch`:

```text
Selecting slot 1 at 0x102000 and restarting.
LED test image B, active rBoot slot 1, flash address 0x102000, next update target slot 0
```

After sending `switch` from B:

```text
Selecting slot 0 at 0x2000 and restarting.
LED test image A, active rBoot slot 0, flash address 0x2000, next update target slot 1
```

No exception appeared in the final A/B runs. The boot ROM reported flash boot mode `(3,7)` or `(3,6)`; rBoot printed Big flash mode and both slot addresses. The final app emitted no softAP startup line after it disabled the default AP.

The source timer intervals are 100 ms in A and 1000 ms in B. COM8 cannot observe the LED electrically or visually, so visible blinking and GPIO2 polarity remain to be confirmed by looking at the connected board. GPIO2 is commonly active-low on development boards.

## Boot strap conditions

For normal execution from flash: GPIO0 high, GPIO2 high/pulled up, GPIO15 low. For esptool download mode: GPIO0 low during reset, GPIO2 high, GPIO15 low. Esptool successfully entered download mode and the ROM boot log subsequently showed flash boot. The voltages were not separately measured.

## Recovery from the original backup

The backup remains outside the project build tree. To restore the original full flash if needed, use this command only when recovery is required:

```powershell
$Python = (Get-Command python).Source
$Esptool = Join-Path $env:USERPROFILE '.platformio\packages\tool-esptoolpy\esptool.py'
& $Python $Esptool --chip esp8266 --port COM8 --baud 115200 `
  --before default_reset --after hard_reset write_flash `
  --flash_mode keep --flash_freq keep --flash_size keep `
  0x000000 'C:\Users\Admin\Documents\Codex\2026-12-24\do\outputs\esp12f_flash_backup.bin'
```

This full-chip restoration command was **not** run. It intentionally writes the complete 4 MiB backup and is only for recovery.

## Scope boundary (Stage 1 record)

The `switch` command only changes rBoot's next boot slot among the two images already installed. It is not firmware update functionality. No custom UART updater, SHA-256 update verification, RSA signature verification, or Wi-Fi OTA was implemented.

## Stage 2 UART updater tests (2026-12-25)

COM7 was identified by esptool v3.0 as ESP8266EX with 4 MiB flash (`0x5E/0x4016`). Live config selected Slot B (`current_rom=1`); the partition table confirmed Slot 0 at `0x2000` and Slot 1 at `0x102000`, each `0xF8000` bytes.

### One-time ROM bootstrap

The approved Slot A image was 249,344 bytes with SHA-256 `5EFB5A2AD65A52A7C36232778479299AA4A06A4F8829E0EDF0A0F247E18BB90D`. The targeted write command was:

```powershell
& $Python $Esptool --chip esp8266 --port COM7 --baud 115200 --before default_reset --after no_reset write_flash `
  --flash_mode dio --flash_freq 40m --flash_size 4MB `
  0x002000 'C:\Users\Admin\OneDrive\Desktop\esp_security\firmware\slot_a\out\Esp8266\debug\firmware\rom0.bin'
```

Esptool reported `Wrote 249344 bytes ... at 0x00002000` and `Hash of data verified`. A full image-length readback also matched the expected SHA-256. The image occupies `0x2000` through `0x3EDFF`; sector rounding ended at `0x3F000`, within Slot 0.

After image verification, only `current_rom` in the rBoot config changed from 1 to 0 (config byte offset `0x03`, flash address `0x1003`). The 4 KiB config readback matched SHA-256 `5F91BE005D94A55C5B35B96A4D750B43DDFE28A1A98F32C61EEF3FCFA3F1A145`; mode, count, both ROM addresses, and all other bytes were preserved for that bootstrap write.

### Custom UART round trip

- Bootstrap QUERY on COM7 reported active Slot 0 and inactive Slot 1 at `0x102000`.
- Slot A→B sent `rom1.bin`; the embedded updater selected inactive Slot 1, verified readback SHA-256 `4F485551C1CEABC173A5C55B2D67B217A9523B0D5DEBEAAA88624B33B05525FA`, activated it, and post-reboot QUERY confirmed Slot 1. The first uploader confirmation string mistakenly labeled the inactive base as the active address; follow-up QUERY and rBoot config readback confirmed Slot 1 at `0x102000`. The output wording was fixed before B→A.
- Slot B→A sent `rom0.bin`; the embedded updater selected inactive Slot 0, verified readback SHA-256 `5EFB5A2AD65A52A7C36232778479299AA4A06A4F8829E0EDF0A0F247E18BB90D`, activated it, and post-reboot QUERY confirmed Slot 0.
- Final live QUERY reports active Slot 0 and inactive Slot 1 at `0x102000`. Final rBoot config readback reports `current_rom=0`, `count=2`, `rom0=0x2000`, and `rom1=0x102000`.

No full-flash erase was run. The ROM bootstrap wrote only Slot 0's image sectors and the rBoot config sector; the custom updater wrote only the inactive app slot for each transfer. The bootloader, partition table, SPIFFS, RF/PHY/system data, and recorded full-flash backup were not targeted. The firmware configures 100 ms/1000 ms LED intervals for A/B, but physical LED blinking was not visually observed.
