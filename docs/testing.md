# Build and hardware test status

## Completed

- Read-only ESP8266 and flash identification on COM8.
- Full 4 MiB flash backup, exact-length check and SHA-256 recorded.
- Official Sming 6.2.0 Basic_Ota source and required rBoot/sample submodules obtained.
- Official Basic_Ota hardware configuration generated for 4 MiB; resolved ROM, filesystem, partition-table and SDK-data addresses are documented in `flash_layout.md`.
- Sming framework components and sample app sources compiled during the stock build attempt.

## Blocked / not completed

Windows Application Control blocked the locally built `deps\Sming\Sming\out\Esp8266\debug\tools\esptool2.exe`. The image-helper stage failed, so no complete rBoot binary or ROM firmware image exists. No fast/slow LED variant has been built. No flash write or physical LED test has been performed.

The checked-in MinGW awk also miscalculates Sming's big-flash setting for the second slot address. The sample must be rebuilt with `RBOOT_BIG_FLASH=1` and its generated configuration checked after resolving the image-helper block.

## Expected test behavior after safe installation

- Slot A: onboard D4/GPIO2 LED should be confirmed on the actual NodeMCU variant; if it is active-low, LOW is ON. Firmware A should switch every 100 ms and print its version and slot.
- Slot B: LED should switch every 1000 ms and print its version and slot.

These are targets, not observed results. Initial flashing commands are not provided as executable commands until the bootloader and both variants exist and their sizes/addresses have been verified. Do not run `make flash` or esptool write/erase commands in this stage.
