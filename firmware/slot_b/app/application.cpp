#include <SmingCore.h>
#include <rboot-api.h>
#include "UartUpdater.h"
#include "OtaHttpServer.h"

static constexpr uint8_t LED_PIN = 2; // ESP-12F GPIO2; common dev-board LED wiring is active-low.
static constexpr uint32_t BLINK_INTERVAL_MS = 1000;
static constexpr char SLOT_LABEL = 'B';
static SimpleTimer blinkTimer;
static bool ledOn = false;

static void toggleLed()
{
    ledOn = !ledOn;
    digitalWrite(LED_PIN, ledOn ? LOW : HIGH);
}

void init()
{
    Serial.begin(115200);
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
    Serial << "UART updater ready; binary protocol v1." << endl;
    Serial << "Integrity check: SHA-256 only (no RSA signature authentication yet)." << endl;

    UartUpdater::begin();
    OtaHttpServer::begin(SLOT_LABEL, BLINK_INTERVAL_MS);

    blinkTimer.initializeMs<BLINK_INTERVAL_MS>(toggleLed).start();
}
