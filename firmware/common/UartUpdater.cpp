#include "UartUpdater.h"

#include <SmingCore.h>
#include <rboot-api.h>
#include <Storage.h>
#include <Crypto/Sha2.h>
#include <esp_spi_flash.h>
#include <string.h>

namespace UartUpdater
{
namespace
{
constexpr uint8_t REQUEST_MAGIC_0 = 0xA5;
constexpr uint8_t REQUEST_MAGIC_1 = 0x5A;
constexpr uint8_t RESPONSE_MAGIC_0 = 0x5A;
constexpr uint8_t RESPONSE_MAGIC_1 = 0xA5;
constexpr size_t MAX_PAYLOAD = 512 + 4;
constexpr size_t MAX_FRAME = 7 + MAX_PAYLOAD + 2;
constexpr uint8_t CMD_QUERY = 1;
constexpr uint8_t CMD_BEGIN = 2;
constexpr uint8_t CMD_DATA = 3;
constexpr uint8_t CMD_VERIFY = 4;
constexpr uint8_t CMD_ACTIVATE = 5;
constexpr uint8_t STATUS_OK = 0;
constexpr uint8_t STATUS_BAD_REQUEST = 1;
constexpr uint8_t STATUS_BUSY = 2;
constexpr uint8_t STATUS_FLASH = 3;
constexpr uint8_t STATUS_VERIFY = 4;
constexpr size_t FLASH_READ_SIZE = 256;

uint8_t frame[MAX_FRAME];
size_t frameSize = 0;
bool frameStarted = false;
bool updating = false;
bool verified = false;
uint32_t expectedSize = 0;
uint32_t receivedSize = 0;
uint8_t activeSlot = 0;
uint8_t targetSlot = 0;
Storage::Partition targetPartition;
rboot_write_status writeStatus{};
uint8_t expectedHash[32]{};
uint16_t lastDataSequence = 0xFFFF;
uint32_t lastDataOffset = 0;
uint16_t lastDataLength = 0;
uint16_t lastBeginSequence = 0xFFFF;
uint32_t lastBeginSize = 0;
uint8_t lastBeginHash[32]{};
uint16_t lastVerifySequence = 0xFFFF;
SimpleTimer updateTimeout;

void updateExpired()
{
    // An interrupted transfer leaves an incomplete inactive image, but never changes rBoot selection.
    updating = false;
    verified = false;
}

uint16_t read16(const uint8_t* p)
{
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

uint32_t read32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void put16(uint8_t* p, uint16_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

void put32(uint8_t* p, uint32_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

uint16_t crc16(const uint8_t* data, size_t size)
{
    uint16_t crc = 0xFFFF;
    while(size--) {
        crc ^= uint16_t(*data++) << 8;
        for(uint8_t i = 0; i < 8; ++i) {
            crc = (crc & 0x8000) ? uint16_t((crc << 1) ^ 0x1021) : uint16_t(crc << 1);
        }
    }
    return crc;
}

void sendResponse(uint8_t command, uint16_t sequence, uint8_t status, const uint8_t* payload = nullptr,
                  uint16_t length = 0)
{
    uint8_t out[MAX_FRAME];
    out[0] = RESPONSE_MAGIC_0;
    out[1] = RESPONSE_MAGIC_1;
    out[2] = command | 0x80;
    put16(out + 3, sequence);
    put16(out + 5, length + 1);
    out[7] = status;
    if(length && payload) {
        memcpy(out + 8, payload, length);
    }
    const uint16_t crc = crc16(out + 2, 6 + length);
    put16(out + 8 + length, crc);
    Serial.write(out, 10 + length);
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

bool imageValid(uint32_t address, uint32_t size)
{
    uint8_t header[16];
    if(size < sizeof(header) + 9 || flashmem_read(header, address, sizeof(header)) != sizeof(header) ||
       header[0] != 0xEA || header[1] != 0x04) {
        return false;
    }

    // esptool2 -boot2 format: 16-byte EA header, irom bytes, then a standard E9 RAM image.
    const uint32_t iromLength = read32(header + 12);
    uint32_t pos = sizeof(header) + iromLength;
    uint8_t standardHeader[8];
    if(iromLength == 0 || pos + sizeof(standardHeader) > size ||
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
            for(uint16_t i = 0; i < n; ++i) checksum ^= block[i];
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

bool verifyImage(uint8_t digest[32])
{
    Crypto::Sha256 hash;
    uint8_t block[FLASH_READ_SIZE];
    uint32_t offset = 0;
    while(offset < expectedSize) {
        const uint16_t n = uint16_t((expectedSize - offset) > sizeof(block) ? sizeof(block) : (expectedSize - offset));
        if(flashmem_read(block, targetPartition.address() + offset, n) != n) return false;
        hash.update(block, n);
        offset += n;
    }
    const auto actual = hash.getHash();
    memcpy(digest, actual.data(), 32);
    return memcmp(digest, expectedHash, 32) == 0 && imageValid(targetPartition.address(), expectedSize);
}

void handleFrame()
{
    const uint8_t command = frame[2];
    const uint16_t sequence = read16(frame + 3);
    const uint16_t length = read16(frame + 5);
    const uint16_t suppliedCrc = read16(frame + 7 + length);
    if(crc16(frame + 2, 5 + length) != suppliedCrc) {
        sendResponse(command, sequence, STATUS_BAD_REQUEST);
        return;
    }
    const uint8_t* payload = frame + 7;
    Storage::Partition slot0, slot1;
    rboot_config config{};
    if(command == CMD_QUERY) {
        if(length != 0 || !findSlots(slot0, slot1, config)) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const uint8_t current = rboot_get_current_rom();
        if(current > 1) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const uint8_t other = uint8_t(1 - current);
        const Storage::Partition part = other == 0 ? slot0 : slot1;
        uint8_t response[10];
        response[0] = current;
        response[1] = other;
        put32(response + 2, part.address());
        put32(response + 6, part.size());
        sendResponse(command, sequence, STATUS_OK, response, sizeof(response));
        return;
    }

    if(command == CMD_BEGIN) {
        if(updating && sequence == lastBeginSequence && length == 36 &&
           read32(payload) == lastBeginSize && memcmp(payload + 4, lastBeginHash, 32) == 0) {
            sendResponse(command, sequence, STATUS_OK);
            return;
        }
        if(updating || length != 36 || !findSlots(slot0, slot1, config)) {
            sendResponse(command, sequence, updating ? STATUS_BUSY : STATUS_BAD_REQUEST);
            return;
        }
        activeSlot = rboot_get_current_rom();
        if(activeSlot > 1) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        targetSlot = uint8_t(1 - activeSlot);
        targetPartition = targetSlot == 0 ? slot0 : slot1;
        expectedSize = read32(payload);
        if(expectedSize < 17 || expectedSize > targetPartition.size() ||
           ((expectedSize + 3U) & ~3U) > targetPartition.size()) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        memcpy(expectedHash, payload + 4, sizeof(expectedHash));
        memcpy(lastBeginHash, expectedHash, sizeof(lastBeginHash));
        lastBeginSize = expectedSize;
        lastBeginSequence = sequence;
        writeStatus = rboot_write_init(targetPartition.address());
        receivedSize = 0;
        verified = false;
        lastDataSequence = 0xFFFF;
        updating = true;
        updateTimeout.initializeMs<30000>(updateExpired).startOnce();
        sendResponse(command, sequence, STATUS_OK);
        return;
    }

    if(command == CMD_DATA) {
        if(!updating || length < 5 || length > 4 + 512) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const uint32_t offset = read32(payload);
        const uint16_t dataLength = length - 4;
        if(sequence == lastDataSequence && offset == lastDataOffset && dataLength == lastDataLength) {
            sendResponse(command, sequence, STATUS_OK);
            return;
        }
        if(offset != receivedSize || dataLength > expectedSize - receivedSize) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        if(!rboot_write_flash(&writeStatus, payload + 4, dataLength)) {
            updating = false;
            sendResponse(command, sequence, STATUS_FLASH);
            return;
        }
        receivedSize += dataLength;
        lastDataSequence = sequence;
        lastDataOffset = offset;
        lastDataLength = dataLength;
        updateTimeout.initializeMs<30000>(updateExpired).startOnce();
        sendResponse(command, sequence, STATUS_OK);
        return;
    }

    if(command == CMD_VERIFY) {
        if(verified && sequence == lastVerifySequence && length == 0) {
            sendResponse(command, sequence, STATUS_OK, expectedHash, sizeof(expectedHash));
            return;
        }
        if(!updating || length != 0 || receivedSize != expectedSize || !rboot_write_end(&writeStatus)) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        uint8_t digest[32];
        if(!verifyImage(digest)) {
            updating = false;
            updateTimeout.stop();
            sendResponse(command, sequence, STATUS_VERIFY);
            return;
        }
        updating = false;
        updateTimeout.stop();
        verified = true;
        lastVerifySequence = sequence;
        sendResponse(command, sequence, STATUS_OK, digest, sizeof(digest));
        return;
    }

    if(command == CMD_ACTIVATE) {
        if(length != 0 || !verified || rboot_get_current_rom() != activeSlot ||
           !rboot_set_current_rom(targetSlot)) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        sendResponse(command, sequence, STATUS_OK);
        delay(100);
        System.restart();
        return;
    }
    sendResponse(command, sequence, STATUS_BAD_REQUEST);
}

void receiveData(Stream& stream, char, uint16_t)
{
    while(stream.available()) {
        const uint8_t byte = uint8_t(stream.read());
        if(!frameStarted) {
            if(byte == REQUEST_MAGIC_0) {
                frame[0] = byte;
                frameSize = 1;
                frameStarted = true;
            }
            continue;
        }
        if(frameSize == 1 && byte != REQUEST_MAGIC_1) {
            frameStarted = byte == REQUEST_MAGIC_0;
            frameSize = frameStarted ? 1 : 0;
            continue;
        }
        frame[frameSize++] = byte;
        if(frameSize == 7) {
            const uint16_t length = read16(frame + 5);
            if(length > MAX_PAYLOAD) {
                frameStarted = false;
                frameSize = 0;
                continue;
            }
        }
        if(frameSize >= 7) {
            const uint16_t length = read16(frame + 5);
            if(frameSize == size_t(9 + length)) {
                handleFrame();
                frameStarted = false;
                frameSize = 0;
            }
        }
        if(frameSize >= MAX_FRAME) {
            frameStarted = false;
            frameSize = 0;
        }
    }
}
} // namespace

void begin()
{
    Serial.onDataReceived(receiveData);
}
} // namespace UartUpdater
