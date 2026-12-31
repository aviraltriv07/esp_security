#include "FirmwareUpdater.h"
#include "FirmwareHealth.h"
#include "FirmwareSignature.h"

#include <SmingCore.h>
#include <rboot-api.h>
#include <Storage.h>
#include <Crypto/Sha2.h>
#include <esp_spi_flash.h>
#include <string.h>

extern "C" void system_soft_wdt_feed(void);

namespace FirmwareUpdater
{
namespace
{
constexpr uint32_t MIN_IMAGE_SIZE = 17;
constexpr uint32_t IDLE_TIMEOUT_MS = 30000;
constexpr size_t FLASH_WRITE_CHUNK = 512; // rboot_write_flash mallocs (len + extra_count) and caps at 4 KiB.
constexpr size_t FLASH_READ_SIZE = 256;

bool updating = false;
bool verified = false;
bool rebootPending = false;
Source owner = Source::None;
uint8_t activeSlot = 0;
uint8_t targetSlot = 0;
Storage::Partition targetPartition;
rboot_write_status writeStatus{};
uint32_t expectedSize = 0;
uint32_t receivedSize = 0;
uint32_t expectedBuildId = 0;
uint8_t expectedHash[32]{};
uint8_t headerProbe[16]{};
size_t headerProbeCount = 0;
bool headerChecked = false;
SimpleTimer updateTimeout;
SimpleTimer restartTimer;

uint32_t read32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void resetSessionLocked()
{
    updateTimeout.stop();
    updating = false;
    verified = false;
    owner = Source::None;
    expectedSize = 0;
    receivedSize = 0;
    expectedBuildId = 0;
    headerProbeCount = 0;
    headerChecked = false;
    memset(expectedHash, 0, sizeof(expectedHash));
    memset(headerProbe, 0, sizeof(headerProbe));
}

void updateExpired()
{
    // An interrupted transfer leaves an incomplete inactive image, never changes rBoot selection.
    if(updating && !rebootPending) {
        resetSessionLocked();
    }
}

void restartCallback()
{
    System.restart();
}

void armTimeout()
{
    updateTimeout.initializeMs<IDLE_TIMEOUT_MS>(updateExpired).startOnce();
}

bool findSlots(Storage::Partition& slot0, Storage::Partition& slot1, rboot_config& config)
{
    config = rboot_get_config();
    slot0 = Storage::findPartition("rom0");
    slot1 = Storage::findPartition("rom1");
    if(config.count != 2 || !slot0 || !slot1 || slot0.size() == 0 || slot1.size() == 0 ||
       !slot0.verify(Storage::Partition::SubType::App::ota0) ||
       !slot1.verify(Storage::Partition::SubType::App::ota1)) {
        return false;
    }
    const uint32_t slot0Start = slot0.address();
    const uint32_t slot1Start = slot1.address();
    const uint32_t slot0End = slot0Start + slot0.size();
    const uint32_t slot1End = slot1Start + slot1.size();
    const bool overlap = slot0Start < slot1End && slot1Start < slot0End;
    return !overlap && config.roms[0] == slot0Start && config.roms[1] == slot1Start;
}

bool writeAll(const uint8_t* data, size_t length)
{
    size_t pos = 0;
    while(pos < length) {
        const size_t remaining = length - pos;
        const uint16_t n = uint16_t(remaining > FLASH_WRITE_CHUNK ? FLASH_WRITE_CHUNK : remaining);
        if(!rboot_write_flash(&writeStatus, data + pos, n)) {
            return false;
        }
        system_soft_wdt_feed();
        pos += n;
    }
    return true;
}

bool verifyImage(uint8_t digest[32])
{
    Crypto::Sha256 hash;
    uint8_t block[FLASH_READ_SIZE];
    uint32_t offset = 0;
    while(offset < expectedSize) {
        const uint16_t n =
            uint16_t((expectedSize - offset) > sizeof(block) ? sizeof(block) : (expectedSize - offset));
        if(flashmem_read(block, targetPartition.address() + offset, n) != n) {
            return false;
        }
        hash.update(block, n);
        offset += n;
        if((offset & 0x3FFF) == 0) {
            system_soft_wdt_feed();
        }
    }
    const auto actual = hash.getHash();
    memcpy(digest, actual.data(), 32);
    return memcmp(digest, expectedHash, 32) == 0 && validateImageAt(targetPartition.address(), expectedSize);
}

bool checkBoot2HeaderPrefix()
{
    if(headerProbeCount >= 2 && (headerProbe[0] != 0xEA || headerProbe[1] != 0x04)) {
        return false;
    }
    if(headerProbeCount >= sizeof(headerProbe)) {
        const uint32_t iromLength = read32(headerProbe + 12);
        if(iromLength == 0 || iromLength > expectedSize || sizeof(headerProbe) + iromLength + 9 > expectedSize) {
            return false;
        }
    }
    return true;
}
} // namespace

bool querySlots(SlotInfo& info)
{
    Storage::Partition slot0, slot1;
    rboot_config config{};
    if(!findSlots(slot0, slot1, config)) {
        return false;
    }
    const uint8_t current = rboot_get_current_rom();
    if(current > 1) {
        return false;
    }
    const uint8_t other = uint8_t(1 - current);
    const Storage::Partition activePart = current == 0 ? slot0 : slot1;
    const Storage::Partition targetPart = other == 0 ? slot0 : slot1;
    info.activeSlot = current;
    info.targetSlot = other;
    info.activeAddress = activePart.address();
    info.activeSize = activePart.size();
    info.targetAddress = targetPart.address();
    info.targetSize = targetPart.size();
    return true;
}

Status begin(Source source, const uint8_t* manifestBytes, size_t manifestLength, const uint8_t* signature,
             size_t signatureLength, SlotInfo* outInfo)
{
    if(source == Source::None || manifestBytes == nullptr || signature == nullptr) {
        return Status::BadRequest;
    }
    if(!FirmwareHealth::isReady()) {
        return Status::BadRequest;
    }
    if(FirmwareHealth::isPending()) {
        return Status::Busy;
    }
    if(updating || rebootPending) {
        return Status::Busy;
    }
    // Allow a new session to replace a previously verified-but-unactivated session?
    // Keep simple: only clear stale unactivated verified state when starting a new update.
    if(verified) {
        resetSessionLocked();
    }

    FirmwareSignature::Manifest manifest{};
    if(!FirmwareSignature::parseAndVerify(manifestBytes, manifestLength, signature, signatureLength, manifest)) {
        return Status::AuthenticationError;
    }

    Storage::Partition slot0, slot1;
    rboot_config config{};
    if(!findSlots(slot0, slot1, config)) {
        return Status::BadRequest;
    }
    const uint8_t current = rboot_get_current_rom();
    if(current > 1) {
        return Status::BadRequest;
    }
    const uint8_t other = uint8_t(1 - current);
    const Storage::Partition activePart = current == 0 ? slot0 : slot1;
    const Storage::Partition targetPart = other == 0 ? slot0 : slot1;

    // Never allow writing outside the inactive partition, and account for rBoot's 4-byte padding.
    if(manifest.imageSize < MIN_IMAGE_SIZE || manifest.imageSize > targetPart.size() ||
       ((manifest.imageSize + 3U) & ~3U) > targetPart.size()) {
        return Status::BadRequest;
    }
    // Explicit safety invariant: target address must never match active slot.
    if(targetPart.address() == activePart.address()) {
        return Status::BadRequest;
    }

    activeSlot = current;
    targetSlot = other;
    targetPartition = targetPart;
    expectedSize = manifest.imageSize;
    receivedSize = 0;
    expectedBuildId = manifest.buildId;
    memcpy(expectedHash, manifest.sha256, sizeof(expectedHash));
    headerProbeCount = 0;
    headerChecked = false;
    memset(headerProbe, 0, sizeof(headerProbe));
    writeStatus = rboot_write_init(targetPartition.address());
    owner = source;
    verified = false;
    updating = true;
    armTimeout();

    if(outInfo != nullptr) {
        outInfo->activeSlot = current;
        outInfo->targetSlot = other;
        outInfo->activeAddress = activePart.address();
        outInfo->activeSize = activePart.size();
        outInfo->targetAddress = targetPart.address();
        outInfo->targetSize = targetPart.size();
    }
    return Status::Ok;
}

Status writeChunk(Source source, const uint8_t* data, size_t length)
{
    if(!updating || owner != source || rebootPending) {
        return Status::BadRequest;
    }
    if(length == 0) {
        return Status::Ok;
    }
    if(data == nullptr || length > (expectedSize - receivedSize)) {
        resetSessionLocked();
        return Status::BadRequest;
    }

    // Validate the esptool2 -boot2 header before erasing the first sector of the inactive slot.
    if(!headerChecked) {
        const size_t needed = sizeof(headerProbe) - headerProbeCount;
        const size_t copyLen = length < needed ? length : needed;
        memcpy(headerProbe + headerProbeCount, data, copyLen);
        headerProbeCount += copyLen;
        if(!checkBoot2HeaderPrefix()) {
            resetSessionLocked();
            return Status::BadRequest;
        }
        if(headerProbeCount < sizeof(headerProbe)) {
            // Wait until we have the full 16-byte header before touching flash.
            receivedSize += uint32_t(length);
            armTimeout();
            return Status::Ok;
        }
        headerChecked = true;
        if(!writeAll(headerProbe, sizeof(headerProbe))) {
            resetSessionLocked();
            return Status::FlashError;
        }
        const size_t remaining = length - copyLen;
        if(remaining > 0 && !writeAll(data + copyLen, remaining)) {
            resetSessionLocked();
            return Status::FlashError;
        }
        receivedSize += uint32_t(length);
        armTimeout();
        return Status::Ok;
    }

    if(!writeAll(data, length)) {
        resetSessionLocked();
        return Status::FlashError;
    }
    receivedSize += uint32_t(length);
    armTimeout();
    return Status::Ok;
}

Status verify(Source source, uint8_t actualDigestOut[32])
{
    if(!updating || owner != source || rebootPending) {
        return Status::BadRequest;
    }
    if(!headerChecked || receivedSize != expectedSize) {
        resetSessionLocked();
        return Status::BadRequest;
    }
    if(!rboot_write_end(&writeStatus)) {
        resetSessionLocked();
        return Status::FlashError;
    }
    uint8_t digest[32]{};
    const bool ok = verifyImage(digest);
    if(actualDigestOut != nullptr) {
        memcpy(actualDigestOut, digest, 32);
    }
    if(!ok) {
        resetSessionLocked();
        return Status::VerifyError;
    }
    updateTimeout.stop();
    updating = false;
    verified = true;
    return Status::Ok;
}

Status activate(Source source, bool scheduleReboot, uint32_t rebootDelayMs)
{
    if(!verified || owner != source || rebootPending) {
        return Status::BadRequest;
    }
    if(rboot_get_current_rom() != activeSlot) {
        resetSessionLocked();
        return Status::BadRequest;
    }
    if(!FirmwareHealth::stagePending(activeSlot, targetSlot, expectedBuildId)) {
        resetSessionLocked();
        return Status::FlashError;
    }
    if(!rboot_set_current_rom(targetSlot)) {
        FirmwareHealth::cancelPending();
        resetSessionLocked();
        return Status::FlashError;
    }
    rebootPending = true;
    if(scheduleReboot) {
        restartTimer.initializeMs(rebootDelayMs, restartCallback).startOnce();
    }
    return Status::Ok;
}

void abort(Source source)
{
    if(source != Source::None && owner == source && !rebootPending) {
        resetSessionLocked();
    }
}

void restartNow()
{
    System.restart();
}

bool isBusy()
{
    return updating || rebootPending;
}

SessionSnapshot getSnapshot()
{
    SessionSnapshot snap;
    snap.updating = updating;
    snap.verified = verified;
    snap.rebootPending = rebootPending;
    snap.source = owner;
    snap.activeSlot = activeSlot;
    snap.targetSlot = targetSlot;
    snap.targetAddress = targetPartition ? targetPartition.address() : 0;
    snap.targetSize = targetPartition ? targetPartition.size() : 0;
    snap.expectedSize = expectedSize;
    snap.receivedSize = receivedSize;
    snap.expectedBuildId = expectedBuildId;
    memcpy(snap.expectedHash, expectedHash, sizeof(expectedHash));
    return snap;
}

const char* sourceName(Source source)
{
    switch(source) {
    case Source::Uart:
        return "uart";
    case Source::Http:
        return "http";
    default:
        return "none";
    }
}

bool validateImageAt(uint32_t address, uint32_t size)
{
    uint8_t header[16];
    if(size < sizeof(header) + 9 || flashmem_read(header, address, sizeof(header)) != sizeof(header) ||
       header[0] != 0xEA || header[1] != 0x04) {
        return false;
    }

    // esptool2 -boot2 format: 16-byte EA header, irom bytes, then a standard E9 RAM image.
    const uint32_t iromLength = read32(header + 12);
    if(iromLength == 0 || iromLength > size - sizeof(header)) {
        return false;
    }
    uint32_t pos = sizeof(header) + iromLength;
    uint8_t standardHeader[8];
    if(pos + sizeof(standardHeader) > size ||
       flashmem_read(standardHeader, address + pos, sizeof(standardHeader)) != sizeof(standardHeader) ||
       standardHeader[0] != 0xE9 || standardHeader[1] == 0 || standardHeader[1] > 16) {
        return false;
    }
    const uint8_t segmentCount = standardHeader[1];
    pos += sizeof(standardHeader);
    uint8_t checksum = 0xEF;
    uint8_t block[FLASH_READ_SIZE];
    for(uint8_t segment = 0; segment < segmentCount; ++segment) {
        uint8_t segmentHeader[8];
        if(pos + sizeof(segmentHeader) > size ||
           flashmem_read(segmentHeader, address + pos, sizeof(segmentHeader)) != sizeof(segmentHeader)) {
            return false;
        }
        pos += sizeof(segmentHeader);
        const uint32_t segmentLength = read32(segmentHeader + 4);
        if(segmentLength == 0 || segmentLength > size - pos) {
            return false;
        }
        uint32_t remaining = segmentLength;
        uint32_t cursor = address + pos;
        while(remaining) {
            const uint16_t n = uint16_t(remaining > sizeof(block) ? sizeof(block) : remaining);
            if(flashmem_read(block, cursor, n) != n) {
                return false;
            }
            for(uint16_t i = 0; i < n; ++i) {
                checksum ^= block[i];
            }
            cursor += n;
            remaining -= n;
        }
        pos += segmentLength;
    }

    // esptool2 pads through the next 16-byte boundary, then stores the checksum byte.
    const uint32_t checksumPos = ((pos + 16U) & ~15U) - 1U;
    uint8_t stored = 0;
    return checksumPos < size && flashmem_read(&stored, address + checksumPos, 1) == 1 && stored == checksum;
}
} // namespace FirmwareUpdater
