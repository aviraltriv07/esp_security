#pragma once

#include <stdint.h>

namespace FirmwareHealth
{
using HealthCheck = bool (*)();
enum class FailureReason : uint8_t {
    None = 0,
    BootAttempts = 1,
    InvalidImage = 2,
    HealthTimeout = 3,
    Initialization = 4,
    WifiTimeout = 5,
    ProgressTimeout = 6,
};

struct Snapshot {
    bool pending = false;
    uint8_t confirmedSlot = 0;
    uint8_t pendingSlot = 0xFF;
    uint8_t bootAttempts = 0;
    uint8_t lastFailedSlot = 0xFF;
    uint8_t failureReason = 0;
    uint32_t confirmedBuildId = 0;
    uint32_t pendingBuildId = 0;
};

// Must run at the start of application init, before starting application services.
// Returns false when startup recovery has scheduled a restart.
bool begin();
bool isReady();

// Called only after required application services have initialized.
void initializationComplete();
bool registerHealthCheck(HealthCheck callback);
void reportHealthy();
void reportUnhealthy(FailureReason reason = FailureReason::Initialization);
void reportProgress();
void evaluateHealth();
// Confirms a trial only after initialization, Wi-Fi, and stable-run checks pass.
bool confirmFirmware();

// Reports station connectivity so trial health can require a stable Wi-Fi link.
void wifiConnected();
void wifiDisconnected();

// Persists a verified inactive image as a trial before rBoot is changed.
bool stagePending(uint8_t confirmedSlot, uint8_t pendingSlot, uint32_t buildId);
void cancelPending();
void fail(FailureReason reason);
bool isPending();

Snapshot getSnapshot();
const char* stateName();
} // namespace FirmwareHealth
