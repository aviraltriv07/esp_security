#include "UartUpdater.h"
#include "FirmwareUpdater.h"
#include "FirmwareSignature.h"

#include <SmingCore.h>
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
constexpr uint8_t STATUS_AUTH = 5;

uint8_t frame[MAX_FRAME];
size_t frameSize = 0;
bool frameStarted = false;

// Transport-level retry/idempotency tracking for UART binary protocol v2.
uint16_t lastDataSequence = 0xFFFF;
uint32_t lastDataOffset = 0;
uint16_t lastDataLength = 0;
uint16_t lastBeginSequence = 0xFFFF;
uint8_t lastBeginManifest[FirmwareSignature::MANIFEST_SIZE]{};
uint8_t lastBeginSignature[FirmwareSignature::SIGNATURE_SIZE]{};
uint16_t lastVerifySequence = 0xFFFF;
uint8_t lastVerifyHash[32]{};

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

uint8_t mapStatus(FirmwareUpdater::Status status)
{
    switch(status) {
    case FirmwareUpdater::Status::Ok:
        return STATUS_OK;
    case FirmwareUpdater::Status::Busy:
        return STATUS_BUSY;
    case FirmwareUpdater::Status::FlashError:
        return STATUS_FLASH;
    case FirmwareUpdater::Status::VerifyError:
        return STATUS_VERIFY;
    case FirmwareUpdater::Status::AuthenticationError:
        return STATUS_AUTH;
    default:
        return STATUS_BAD_REQUEST;
    }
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

    if(command == CMD_QUERY) {
        FirmwareUpdater::SlotInfo info;
        if(length != 0 || !FirmwareUpdater::querySlots(info)) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        uint8_t response[11];
        response[0] = 2; // signed-manifest protocol version
        response[1] = info.activeSlot;
        response[2] = info.targetSlot;
        put32(response + 3, info.targetAddress);
        put32(response + 7, info.targetSize);
        sendResponse(command, sequence, STATUS_OK, response, sizeof(response));
        return;
    }

    if(command == CMD_BEGIN) {
        const auto snap = FirmwareUpdater::getSnapshot();
        if(snap.updating && snap.source == FirmwareUpdater::Source::Uart && sequence == lastBeginSequence &&
           length == FirmwareSignature::MANIFEST_SIZE + FirmwareSignature::SIGNATURE_SIZE &&
           memcmp(payload, lastBeginManifest, sizeof(lastBeginManifest)) == 0 &&
           memcmp(payload + sizeof(lastBeginManifest), lastBeginSignature, sizeof(lastBeginSignature)) == 0) {
            sendResponse(command, sequence, STATUS_OK);
            return;
        }
        if(length != FirmwareSignature::MANIFEST_SIZE + FirmwareSignature::SIGNATURE_SIZE) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const auto st = FirmwareUpdater::begin(FirmwareUpdater::Source::Uart, payload,
                                               FirmwareSignature::MANIFEST_SIZE,
                                               payload + FirmwareSignature::MANIFEST_SIZE,
                                               FirmwareSignature::SIGNATURE_SIZE);
        if(st != FirmwareUpdater::Status::Ok) {
            sendResponse(command, sequence, mapStatus(st));
            return;
        }
        lastBeginSequence = sequence;
        memcpy(lastBeginManifest, payload, sizeof(lastBeginManifest));
        memcpy(lastBeginSignature, payload + sizeof(lastBeginManifest), sizeof(lastBeginSignature));
        lastDataSequence = 0xFFFF;
        sendResponse(command, sequence, STATUS_OK);
        return;
    }

    if(command == CMD_DATA) {
        const auto snap = FirmwareUpdater::getSnapshot();
        if(!snap.updating || snap.source != FirmwareUpdater::Source::Uart || length < 5 || length > 4 + 512) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const uint32_t offset = read32(payload);
        const uint16_t dataLength = length - 4;
        if(sequence == lastDataSequence && offset == lastDataOffset && dataLength == lastDataLength) {
            sendResponse(command, sequence, STATUS_OK);
            return;
        }
        if(offset != snap.receivedSize || dataLength > (snap.expectedSize - snap.receivedSize)) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const auto st = FirmwareUpdater::writeChunk(FirmwareUpdater::Source::Uart, payload + 4, dataLength);
        if(st != FirmwareUpdater::Status::Ok) {
            sendResponse(command, sequence, mapStatus(st));
            return;
        }
        lastDataSequence = sequence;
        lastDataOffset = offset;
        lastDataLength = dataLength;
        sendResponse(command, sequence, STATUS_OK);
        return;
    }

    if(command == CMD_VERIFY) {
        const auto snap = FirmwareUpdater::getSnapshot();
        if(snap.verified && snap.source == FirmwareUpdater::Source::Uart && sequence == lastVerifySequence &&
           length == 0) {
            sendResponse(command, sequence, STATUS_OK, lastVerifyHash, sizeof(lastVerifyHash));
            return;
        }
        if(length != 0) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        uint8_t digest[32]{};
        const auto st = FirmwareUpdater::verify(FirmwareUpdater::Source::Uart, digest);
        if(st != FirmwareUpdater::Status::Ok) {
            sendResponse(command, sequence, mapStatus(st));
            return;
        }
        lastVerifySequence = sequence;
        memcpy(lastVerifyHash, digest, sizeof(lastVerifyHash));
        sendResponse(command, sequence, STATUS_OK, digest, sizeof(digest));
        return;
    }

    if(command == CMD_ACTIVATE) {
        if(length != 0) {
            sendResponse(command, sequence, STATUS_BAD_REQUEST);
            return;
        }
        const auto st = FirmwareUpdater::activate(FirmwareUpdater::Source::Uart, false);
        if(st != FirmwareUpdater::Status::Ok) {
            sendResponse(command, sequence, mapStatus(st));
            return;
        }
        sendResponse(command, sequence, STATUS_OK);
        delay(100);
        FirmwareUpdater::restartNow();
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
