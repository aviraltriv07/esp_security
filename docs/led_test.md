# Stage 1 LED firmware and slot-switch test

## Final projects and images

Both projects use the official Sming OTA hardware config and normal ESP8266 startup. The network stack is present because the no-network Sming startup variant crashed in `set_pll`; the LED apps explicitly disable the default softAP and do not connect to Wi-Fi or implement OTA.

- Slot A source: `firmware/slot_a/app/application.cpp`; output `firmware/slot_a/out/Esp8266/debug/firmware/rom0.bin`; 243,936 bytes; GPIO2 toggles every 100 ms.
- Slot B source: `firmware/slot_b/app/application.cpp`; output `firmware/slot_b/out/Esp8266/debug/firmware/rom1.bin`; 243,936 bytes; GPIO2 toggles every 1000 ms.
- Both link scripts map IROM from `0x40202010`; matching low 20-bit offset `0x2000` is valid at flash starts `0x2000` and `0x102000`.
- Both images fit comfortably in the verified 992 KiB slots.

## Serial and temporary switch command

At 115200 baud, each app prints its build label, `rboot_get_current_rom()` slot index, configured flash address, and the other slot index. Typing `switch` followed by Enter calls `rboot_set_current_rom(otherSlot)` and restarts.

This command is only a controlled boot-selection test. It does not copy, download, verify or update firmware. The final automatic update flow remains unimplemented and must write/verify the inactive partition before changing rBoot's selected slot.

## Hardware results

- Booted A: `LED test image A, active rBoot slot 0, flash address 0x2000, next update target slot 1`.
- Sent `switch` from A: `Selecting slot 1 at 0x102000 and restarting.` B reported `active rBoot slot 1, flash address 0x102000, next update target slot 0`.
- Sent `switch` from B: `Selecting slot 0 at 0x2000 and restarting.` A reported `active rBoot slot 0, flash address 0x2000, next update target slot 1`.
- The final logs showed no exception and no softAP startup message. The board remains configured for Slot A.
- GPIO2 code and timer intervals are present in the final builds. Physical LED light and polarity cannot be sensed over COM8 and still need a visual check.
