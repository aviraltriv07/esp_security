#include <SmingCore.h>
#include <rboot-api.h>
#include "UartUpdater.h"
#include "OtaHttpServer.h"
#include "FirmwareHealth.h"
#include "TrialFailureTest.h"

static constexpr uint8_t LED_PIN = 2; // ESP-12F GPIO2; common dev-board LED wiring is active-low.
static constexpr uint32_t BLINK_INTERVAL_MS = 1000;
static constexpr char SLOT_LABEL = 'B';
static SimpleTimer blinkTimer;
static bool ledOn = false;

static void toggleLed()
{
    ledOn = !ledOn;
    digitalWrite(LED_PIN, ledOn ? LOW : HIGH);
#if !defined(HEALTH_TEST_STOP_PROGRESS)
    FirmwareHealth::reportProgress();
#endif
}

static bool requiredServicesHealthy()
{
#if defined(HEALTH_TEST_REQUIRED_SERVICE_FAILURE)
    return false;
#else
    return OtaHttpServer::isReady();
#endif
}

void init()
{
    Serial.begin(115200);
    const bool healthReady = FirmwareHealth::begin();
    if(TrialFailureTest::restartPendingTrial(healthReady, SLOT_LABEL)) return;
#if defined(HEALTH_TEST_INIT_FAILURE)
    FirmwareHealth::fail(FirmwareHealth::FailureReason::Initialization);
    return;
#endif
    WifiAccessPoint.enable(false);
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);

    const uint8_t activeSlot = rboot_get_current_rom();
    const rboot_config config = rboot_get_config();
    Serial << "Firmware image " << SLOT_LABEL << " (LED " << BLINK_INTERVAL_MS << " ms), active rBoot slot "
           << activeSlot;
    if(config.count != 0 && activeSlot < config.count) {
        Serial << ", flash address 0x" << String(config.roms[activeSlot], HEX);
        Serial << ", next update target slot " << ((activeSlot + 1) % config.count);
    }
    Serial << endl;
    Serial << "UART updater ready; signed binary protocol v2." << endl;
    Serial << "Firmware authentication: RSA-2048 PKCS#1 v1.5 with SHA-256." << endl;
    const auto health = FirmwareHealth::getSnapshot();
    Serial << F("Firmware state: ") << FirmwareHealth::stateName() << F(", boot attempts ") << health.bootAttempts;
    if(health.pending) Serial << F(", confirmed slot ") << health.confirmedSlot << F(", trial slot ") << health.pendingSlot;
    Serial << endl;

    UartUpdater::begin();
    FirmwareHealth::registerHealthCheck(requiredServicesHealthy);
#if !defined(HEALTH_TEST_WIFI_UNAVAILABLE)
    OtaHttpServer::begin(SLOT_LABEL, BLINK_INTERVAL_MS);
#endif
#if !defined(HEALTH_TEST_NEVER_CONFIRM)
    FirmwareHealth::reportHealthy();
#endif
    if(!healthReady) Serial << F("Firmware updates disabled: health journal could not be initialized safely.") << endl;

    blinkTimer.initializeMs<BLINK_INTERVAL_MS>(toggleLed).start();
}
