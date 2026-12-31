#pragma once

#include <stdint.h>
#include <stddef.h>

namespace FirmwareUpdater
{
enum class Source : uint8_t {
    None = 0,
    Uart = 1,
    Http = 2,
};

enum class Status : uint8_t {
    Ok = 0,
    BadRequest = 1,
    Busy = 2,
    FlashError = 3,
    VerifyError = 4,
    AuthenticationError = 5,
};

struct SlotInfo {
    uint8_t activeSlot = 0;
    uint8_t targetSlot = 0;
    uint32_t activeAddress = 0;
    uint32_t activeSize = 0;
    uint32_t targetAddress = 0;
    uint32_t targetSize = 0;
};

struct SessionSnapshot {
    bool updating = false;
    bool verified = false;
    bool rebootPending = false;
    Source source = Source::None;
    uint8_t activeSlot = 0;
    uint8_t targetSlot = 0;
    uint32_t targetAddress = 0;
    uint32_t targetSize = 0;
    uint32_t expectedSize = 0;
    uint32_t receivedSize = 0;
    uint32_t expectedBuildId = 0;
    uint8_t expectedHash[32]{};
};

// Queries rBoot config and Sming partition metadata to resolve A/B slots safely.
bool querySlots(SlotInfo& info);

// Begins a firmware update session targeting the inactive slot discovered at runtime.
// Returns Status::Busy if another update session or pending reboot is already active.
Status begin(Source source, const uint8_t* manifest, size_t manifestLength, const uint8_t* signature,
             size_t signatureLength, SlotInfo* outInfo = nullptr);

// Writes a sequential chunk of firmware data to the inactive slot.
// Validates image magic bytes before erasing flash and bounds-checks every write.
Status writeChunk(Source source, const uint8_t* data, size_t length);

// Completes writing, reads back the exact image length from flash, verifies SHA-256
// and validates the ESP8266 esptool2 -boot2 image structure and XOR checksum.
// Does NOT modify rBoot configuration.
Status verify(Source source, uint8_t actualDigestOut[32]);

// Updates rBoot to select the verified inactive slot.
// When scheduleReboot is true, schedules a delayed System.restart() so network responses can flush.
Status activate(Source source, bool scheduleReboot, uint32_t rebootDelayMs = 1000);

// Aborts an active session owned by `source` without changing rBoot configuration.
// Does nothing if another transport owns the session or if a verified reboot is already pending.
void abort(Source source);

// Immediately restarts the device.
void restartNow();

// Returns true if an update transfer is active or a verified reboot is pending.
bool isBusy();

// Returns a snapshot of the current updater state.
SessionSnapshot getSnapshot();

// Converts Source enum to a short lowercase label.
const char* sourceName(Source source);

// Validates an esptool2 -boot2 firmware image stored in flash.
bool validateImageAt(uint32_t address, uint32_t size);
} // namespace FirmwareUpdater
