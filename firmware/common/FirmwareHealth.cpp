#include "FirmwareHealth.h"

#include "FirmwareUpdater.h"

#include <SmingCore.h>
#include <Storage.h>
#include <ets_sys.h>
#include <esp_spi_flash.h>
#include <rboot-api.h>
#include <firmware_health_journal.h>
#include <stddef.h>
#include <string.h>

namespace FirmwareHealth
{
namespace
{
#ifndef OTA_HEALTH_CONFIRM_TIMEOUT_MS
#define OTA_HEALTH_CONFIRM_TIMEOUT_MS 120000UL
#endif

#ifndef OTA_HEALTH_STABILITY_MS
#define OTA_HEALTH_STABILITY_MS 15000UL
#endif

constexpr uint32_t JOURNAL_SECTOR_0 = FW_HEALTH_JOURNAL_SECTOR_0;
constexpr uint32_t JOURNAL_SECTOR_1 = FW_HEALTH_JOURNAL_SECTOR_1;
constexpr uint32_t JOURNAL_SECTOR_SIZE = FW_HEALTH_JOURNAL_SECTOR_SIZE;
constexpr uint8_t SLOT_NONE = FW_HEALTH_SLOT_NONE;
constexpr uint8_t STATE_CONFIRMED = FW_HEALTH_STATE_CONFIRMED;
constexpr uint8_t STATE_PENDING = FW_HEALTH_STATE_PENDING;
constexpr uint8_t STATE_FAILED = FW_HEALTH_STATE_FAILED;
constexpr uint8_t STATE_ROLLED_BACK = FW_HEALTH_STATE_ROLLED_BACK;
constexpr uint32_t CONFIRM_TIMEOUT_MS = OTA_HEALTH_CONFIRM_TIMEOUT_MS;
constexpr uint32_t STABILITY_MS = OTA_HEALTH_STABILITY_MS;
#ifndef OTA_HEALTH_PROGRESS_TIMEOUT_MS
#define OTA_HEALTH_PROGRESS_TIMEOUT_MS 30000UL
#endif
#ifndef OTA_HEALTH_REQUIRE_WIFI
#define OTA_HEALTH_REQUIRE_WIFI 1
#endif
constexpr uint32_t PROGRESS_TIMEOUT_MS = OTA_HEALTH_PROGRESS_TIMEOUT_MS;
using JournalRecord = fw_health_record_t;

struct JournalLocation {
    JournalRecord record{};
    uint32_t address = 0;
    bool valid = false;
};

JournalRecord currentRecord{};
bool recordLoaded = false;
bool initialized = false;
bool initComplete = false;
bool stationConnected = false;
SimpleTimer watchdogFeedTimer;
SimpleTimer confirmTimeout;
SimpleTimer stableTimer;
SimpleTimer evaluateTimer;
HealthCheck healthChecks[4]{};
uint8_t healthCheckCount = 0;
uint32_t lastProgressMs = 0;
bool progressReported = false;
bool stableTimerArmed = false;

bool recordValid(const JournalRecord& record)
{
    return fw_health_record_valid(&record) != 0;
}

bool isErased(const uint8_t* data, size_t length)
{
    for(size_t i = 0; i < length; ++i) {
        if(data[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

bool readJournal(JournalLocation& latest, bool& completelyErased)
{
    latest = JournalLocation{};
    completelyErased = true;
    const uint32_t sectors[] = {JOURNAL_SECTOR_0, JOURNAL_SECTOR_1};
    uint8_t raw[sizeof(JournalRecord)];
    for(uint8_t sector = 0; sector < 2; ++sector) {
        for(uint32_t offset = 0; offset + sizeof(JournalRecord) <= JOURNAL_SECTOR_SIZE;
            offset += sizeof(JournalRecord)) {
            const uint32_t address = sectors[sector] + offset;
            if(flashmem_read(raw, address, sizeof(raw)) != sizeof(raw)) {
                return false;
            }
            if(isErased(raw, sizeof(raw))) {
                continue;
            }
            completelyErased = false;
            JournalRecord candidate{};
            memcpy(&candidate, raw, sizeof(candidate));
            if(!recordValid(candidate)) {
                continue;
            }
            if(!latest.valid || int32_t(candidate.sequence - latest.record.sequence) > 0) {
                latest.record = candidate;
                latest.address = address;
                latest.valid = true;
            }
        }
    }
    return true;
}

bool flashLayoutSafe()
{
    if(flashmem_get_size_bytes() < JOURNAL_SECTOR_1 + JOURNAL_SECTOR_SIZE) {
        return false;
    }
    FirmwareUpdater::SlotInfo slots{};
    if(!FirmwareUpdater::querySlots(slots)) {
        return false;
    }
    const uint32_t journalEnd = JOURNAL_SECTOR_1 + JOURNAL_SECTOR_SIZE;
    const auto overlapsJournal = [journalEnd](uint32_t start, uint32_t size) {
        return start < journalEnd && JOURNAL_SECTOR_0 < start + size;
    };
    if(overlapsJournal(slots.activeAddress, slots.activeSize) ||
       overlapsJournal(slots.targetAddress, slots.targetSize)) {
        return false;
    }
    for(auto partition : Storage::findPartition()) {
        if(partition && partition.size() != 0 && overlapsJournal(partition.address(), partition.size())) {
            return false;
        }
    }
    return true;
}

bool writeRecord(JournalRecord next)
{
    JournalLocation latest{};
    bool erased = false;
    if(!readJournal(latest, erased)) {
        return false;
    }
    if(!latest.valid && !erased) {
        return false;
    }
    next.sequence = latest.valid ? latest.record.sequence + 1U : 1U;
    fw_health_prepare_record(&next);

    uint32_t targetSector = JOURNAL_SECTOR_0;
    uint32_t targetOffset = JOURNAL_SECTOR_SIZE;
    const uint32_t sectors[] = {JOURNAL_SECTOR_0, JOURNAL_SECTOR_1};
    if(latest.valid) {
        const uint32_t activeSector = latest.address & ~(JOURNAL_SECTOR_SIZE - 1U);
        for(uint32_t offset = 0; offset + sizeof(JournalRecord) <= JOURNAL_SECTOR_SIZE;
            offset += sizeof(JournalRecord)) {
            uint8_t slot[sizeof(JournalRecord)];
            if(flashmem_read(slot, activeSector + offset, sizeof(slot)) != sizeof(slot)) {
                return false;
            }
            if(isErased(slot, sizeof(slot))) {
                targetSector = activeSector;
                targetOffset = offset;
                break;
            }
        }
        if(targetOffset == JOURNAL_SECTOR_SIZE) {
            targetSector = activeSector == JOURNAL_SECTOR_0 ? JOURNAL_SECTOR_1 : JOURNAL_SECTOR_0;
            if(!flashmem_erase_sector(targetSector / JOURNAL_SECTOR_SIZE)) {
                return false;
            }
            targetOffset = 0;
        }
    } else {
        uint8_t slot[sizeof(JournalRecord)];
        bool found = false;
        for(uint8_t i = 0; i < 2 && !found; ++i) {
        for(uint32_t offset = 0; offset + sizeof(JournalRecord) <= JOURNAL_SECTOR_SIZE;
            offset += sizeof(JournalRecord)) {
                if(flashmem_read(slot, sectors[i] + offset, sizeof(slot)) != sizeof(slot)) {
                    return false;
                }
                if(isErased(slot, sizeof(slot))) {
                    targetSector = sectors[i];
                    targetOffset = offset;
                    found = true;
                    break;
                }
            }
        }
        if(!found) {
            return false;
        }
    }

    const uint32_t address = targetSector + targetOffset;
    if(flashmem_write(reinterpret_cast<const uint8_t*>(&next), address, sizeof(next)) != sizeof(next)) {
        return false;
    }
    JournalRecord verify{};
    if(flashmem_read(&verify, address, sizeof(verify)) != sizeof(verify) || !recordValid(verify)) {
        return false;
    }
    currentRecord = verify;
    recordLoaded = true;
    return true;
}

bool setRbootSlot(uint8_t slot)
{
    if(!rboot_set_current_rom(slot)) {
        return false;
    }
    return rboot_get_current_rom() == slot;
}

void restartAfterRecovery()
{
    System.restart();
}

void feedWatchdogs()
{
    // Sming's WDT.alive() feeds the SDK software watchdog. Feed the low-level
    // ESP8266 watchdog too because this module explicitly enables it below.
    WDT.alive();
    wdt_feed();
}

void rollback(uint8_t reason)
{
    confirmTimeout.stop();
    stableTimer.stop();
    stableTimerArmed = false;
    const uint8_t failedSlot = currentRecord.state == STATE_PENDING ? currentRecord.pendingSlot : SLOT_NONE;
    const uint8_t confirmedSlot = currentRecord.confirmedSlot;
    Serial << F("OTA FAILED: trial firmware in slot ") << failedSlot
           << F(" did not pass health checks (reason ") << reason << F("). Restoring confirmed slot ")
           << confirmedSlot << F(" and restarting.") << endl;
    Serial.flush();
    JournalRecord failed = currentRecord;
    failed.state = STATE_FAILED;
    failed.lastFailedSlot = failedSlot;
    failed.lastFailureReason = reason;
    if(writeRecord(failed)) currentRecord = failed;
    JournalRecord recovered = currentRecord;
    recovered.state = STATE_ROLLED_BACK;
    recovered.pendingSlot = SLOT_NONE;
    recovered.bootAttempts = 0;
    fw_health_set_build_ids(&recovered, fw_health_confirmed_build(&recovered), 0);
    recovered.lastFailedSlot = failedSlot;
    recovered.lastFailureReason = reason;
    if(writeRecord(recovered)) currentRecord = recovered;
    setRbootSlot(currentRecord.confirmedSlot);
    restartAfterRecovery();
}

void confirmationExpired()
{
    rollback((OTA_HEALTH_REQUIRE_WIFI && !stationConnected) ? FW_HEALTH_REASON_WIFI_TIMEOUT
                                                            : FW_HEALTH_REASON_APP_TIMEOUT);
}

void evaluationTick()
{
    evaluateHealth();
}

void reconcilePendingSelection()
{
    const uint8_t currentSlot = rboot_get_current_rom();
    if(currentSlot == currentRecord.confirmedSlot) {
        // Power failed after PENDING was persisted but before rBoot selected it.
        JournalRecord cancelled = currentRecord;
        cancelled.state = STATE_CONFIRMED;
        cancelled.pendingSlot = SLOT_NONE;
        cancelled.lastFailedSlot = SLOT_NONE;
        cancelled.lastFailureReason = FW_HEALTH_REASON_NONE;
        fw_health_set_build_ids(&cancelled, fw_health_confirmed_build(&currentRecord), 0);
        if(writeRecord(cancelled)) currentRecord = cancelled;
        return;
    }
    if(currentSlot != currentRecord.pendingSlot) {
        rollback(FW_HEALTH_REASON_INIT_FAILURE);
        return;
    }
    // rBoot persisted the attempt before jumping into this application. Keeping this
    // counter out of application startup is what covers crashes before init().
    confirmTimeout.initializeMs(CONFIRM_TIMEOUT_MS, confirmationExpired).startOnce();
}

bool confirmFirmwareInternal()
{
    if(!initialized || !initComplete || (OTA_HEALTH_REQUIRE_WIFI && !stationConnected) ||
       currentRecord.state != STATE_PENDING || !progressReported) {
        return false;
    }
    for(uint8_t i = 0; i < healthCheckCount; ++i) {
        if(healthChecks[i] == nullptr || !healthChecks[i]()) return false;
    }
    JournalRecord confirmed = currentRecord;
    confirmed.state = STATE_CONFIRMED;
    confirmed.confirmedSlot = currentRecord.pendingSlot;
    confirmed.pendingSlot = SLOT_NONE;
    confirmed.bootAttempts = 0;
    fw_health_set_build_ids(&confirmed, fw_health_pending_build(&currentRecord), 0);
    confirmed.lastFailedSlot = SLOT_NONE;
    confirmed.lastFailureReason = FW_HEALTH_REASON_NONE;
    if(!writeRecord(confirmed)) {
        rollback(FW_HEALTH_REASON_INIT_FAILURE);
        return false;
    }
    currentRecord = confirmed;
    confirmTimeout.stop();
    stableTimer.stop();
    stableTimerArmed = false;
    Serial << F("Firmware health checks passed; slot ") << currentRecord.confirmedSlot << F(" is CONFIRMED.") << endl;
    return true;
}

void confirmStableTrial()
{
    confirmFirmwareInternal();
}

void updateStableTimer()
{
    if(initialized && initComplete && (!OTA_HEALTH_REQUIRE_WIFI || stationConnected) &&
       progressReported && currentRecord.state == STATE_PENDING) {
        if(!stableTimerArmed) {
            stableTimer.initializeMs(STABILITY_MS, confirmStableTrial).startOnce();
            stableTimerArmed = true;
        }
    } else {
        if(stableTimerArmed) stableTimer.stop();
        stableTimerArmed = false;
    }
}
} // namespace

bool confirmFirmware()
{
    return confirmFirmwareInternal();
}

bool begin()
{
    if(initialized) {
        return true;
    }
    WDT.enable(true);
    ets_wdt_enable();
    watchdogFeedTimer.initializeMs(1000, feedWatchdogs).start();
    if(!flashLayoutSafe()) {
        Serial << F("Firmware health manager refused startup: flash layout or trial journal is invalid.") << endl;
        return false;
    }

    JournalLocation latest{};
    bool completelyErased = false;
    if(!readJournal(latest, completelyErased)) {
        return false;
    }
    const uint8_t currentSlot = rboot_get_current_rom();
    if(currentSlot > 1) {
        return false;
    }
    if(latest.valid) {
        currentRecord = latest.record;
        recordLoaded = true;
    } else {
        if(!completelyErased) {
            Serial << F("Firmware health journal is corrupt; refusing to erase the only recovery state.") << endl;
            return false;
        }
        memset(&currentRecord, 0, sizeof(currentRecord));
        currentRecord.state = STATE_CONFIRMED;
        currentRecord.confirmedSlot = currentSlot;
        currentRecord.pendingSlot = SLOT_NONE;
        currentRecord.lastFailedSlot = SLOT_NONE;
        currentRecord.lastFailureReason = FW_HEALTH_REASON_NONE;
        if(!writeRecord(currentRecord)) {
            return false;
        }
    }

    if(currentRecord.state == STATE_PENDING) {
        reconcilePendingSelection();
        if(currentRecord.state == STATE_PENDING) {
            initialized = true;
            lastProgressMs = millis();
            progressReported = false;
            evaluateTimer.initializeMs(1000, evaluationTick).start();
            return true;
        }
        return false;
    }

    if(currentSlot != currentRecord.confirmedSlot) {
        if(!setRbootSlot(currentRecord.confirmedSlot)) {
            return false;
        }
        restartAfterRecovery();
        return false;
    }
    initialized = true;
    return true;
}

void initializationComplete()
{
    initComplete = true;
    updateStableTimer();
}

bool registerHealthCheck(HealthCheck callback)
{
    if(callback == nullptr || healthCheckCount >= sizeof(healthChecks) / sizeof(healthChecks[0])) return false;
    healthChecks[healthCheckCount++] = callback;
    return true;
}

void reportHealthy()
{
    initializationComplete();
    reportProgress();
}

void reportUnhealthy(FailureReason reason)
{
    fail(reason);
}

void reportProgress()
{
    lastProgressMs = millis();
    progressReported = true;
    updateStableTimer();
}

void evaluateHealth()
{
    if(currentRecord.state != STATE_PENDING || !initialized) return;
    if(!progressReported || uint32_t(millis() - lastProgressMs) > PROGRESS_TIMEOUT_MS) {
        rollback(FW_HEALTH_REASON_PROGRESS_TIMEOUT);
        return;
    }
    if(initComplete && (!OTA_HEALTH_REQUIRE_WIFI || stationConnected)) {
        for(uint8_t i = 0; i < healthCheckCount; ++i) {
            if(healthChecks[i] == nullptr || !healthChecks[i]()) {
                rollback(FW_HEALTH_REASON_INIT_FAILURE);
                return;
            }
        }
    }
}

void wifiConnected()
{
    stationConnected = true;
    updateStableTimer();
}

void wifiDisconnected()
{
    stationConnected = false;
    updateStableTimer();
}

bool isReady()
{
    return initialized;
}

void fail(FailureReason reason)
{
    if(currentRecord.state == STATE_PENDING) {
        rollback(uint8_t(reason));
    }
}

bool stagePending(uint8_t confirmedSlot, uint8_t pendingSlot, uint32_t buildId)
{
    if(!initialized || (currentRecord.state != STATE_CONFIRMED && currentRecord.state != STATE_ROLLED_BACK) ||
       confirmedSlot > 1 || pendingSlot > 1 || buildId == 0 ||
       pendingSlot == confirmedSlot || rboot_get_current_rom() != confirmedSlot) {
        return false;
    }
    JournalRecord pending = currentRecord;
    pending.state = STATE_PENDING;
    pending.confirmedSlot = confirmedSlot;
    pending.pendingSlot = pendingSlot;
    pending.bootAttempts = 0;
    pending.lastFailedSlot = SLOT_NONE;
    pending.lastFailureReason = FW_HEALTH_REASON_NONE;
    fw_health_set_build_ids(&pending, fw_health_confirmed_build(&currentRecord), buildId);
    if(!writeRecord(pending)) {
        return false;
    }
    currentRecord = pending;
    return true;
}

void cancelPending()
{
    if(currentRecord.state != STATE_PENDING) {
        return;
    }
    JournalRecord cancelled = currentRecord;
    cancelled.state = STATE_CONFIRMED;
    cancelled.pendingSlot = SLOT_NONE;
    cancelled.bootAttempts = 0;
    cancelled.lastFailedSlot = SLOT_NONE;
    cancelled.lastFailureReason = FW_HEALTH_REASON_NONE;
    fw_health_set_build_ids(&cancelled, fw_health_confirmed_build(&currentRecord), 0);
    if(writeRecord(cancelled)) {
        currentRecord = cancelled;
    }
}

bool isPending()
{
    return recordLoaded && currentRecord.state == STATE_PENDING;
}

Snapshot getSnapshot()
{
    Snapshot snapshot;
    if(recordLoaded) {
        snapshot.pending = currentRecord.state == STATE_PENDING;
        snapshot.confirmedSlot = currentRecord.confirmedSlot;
        snapshot.pendingSlot = currentRecord.pendingSlot;
        snapshot.bootAttempts = currentRecord.bootAttempts;
        snapshot.lastFailedSlot = currentRecord.lastFailedSlot;
        snapshot.failureReason = currentRecord.lastFailureReason;
        snapshot.confirmedBuildId = fw_health_confirmed_build(&currentRecord);
        snapshot.pendingBuildId = fw_health_pending_build(&currentRecord);
    }
    return snapshot;
}

const char* stateName()
{
    if(!recordLoaded) return "unavailable";
    switch(currentRecord.state) {
    case STATE_PENDING: return "pending";
    case STATE_FAILED: return "failed";
    case STATE_ROLLED_BACK: return "rolled_back";
    default: return "confirmed";
    }
}
} // namespace FirmwareHealth
