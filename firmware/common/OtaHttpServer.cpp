#include "OtaHttpServer.h"
#include "FirmwareUpdater.h"
#include "FirmwareHealth.h"
#include "FirmwareSignature.h"

#include <SmingCore.h>
#include <Network/HttpServer.h>
#include <string.h>

#if __has_include("wifi_config.local.h")
#include "wifi_config.local.h"
#define HAS_LOCAL_WIFI_CONFIG 1
#else
#define HAS_LOCAL_WIFI_CONFIG 0
#define LOCAL_WIFI_SSID ""
#define LOCAL_WIFI_PASSWORD ""
#endif

#ifndef OTA_HTTP_PORT
#define OTA_HTTP_PORT 80
#endif

#ifndef OTA_HOSTNAME
#define OTA_HOSTNAME "esp-security-ota"
#endif

namespace OtaHttpServer
{
namespace
{
char gSlotLabel = '?';
uint32_t gLedIntervalMs = 0;

#if HAS_LOCAL_WIFI_CONFIG
constexpr uint32_t RECONNECT_DELAY_MS = 5000;
constexpr uint32_t REBOOT_DELAY_MS = 1000;
constexpr uint32_t MAX_DISCARD_BYTES = 128U * 1024U;

HttpServer server;
bool serverStarted = false;
SimpleTimer reconnectTimer;

struct UploadContext {
    bool ownsSession = false;
    bool rejected = false;
    HttpStatus errorCode = HTTP_STATUS_BAD_REQUEST;
    String errorMessage;
    uint32_t expectedSize = 0;
    uint32_t receivedSize = 0;
    uint32_t discardedBytes = 0;
    uint8_t manifest[FirmwareSignature::MANIFEST_SIZE]{};
    uint8_t signature[FirmwareSignature::SIGNATURE_SIZE]{};
    uint8_t expectedHash[32]{};
    FirmwareUpdater::SlotInfo slotInfo{};
};

String toHexLower(const uint8_t* data, size_t length)
{
    static constexpr char HEX_CHARS[] = "0123456789abcdef";
    String out;
    out.reserve(length * 2);
    for(size_t i = 0; i < length; ++i) {
        out += HEX_CHARS[(data[i] >> 4) & 0x0F];
        out += HEX_CHARS[data[i] & 0x0F];
    }
    return out;
}

String toHexAddress(uint32_t addr)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "0x%06X", unsigned(addr));
    return String(buf);
}

int hexNibble(char c)
{
    if(c >= '0' && c <= '9') {
        return c - '0';
    }
    if(c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if(c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool parseHex(const String& hex, uint8_t* out, size_t outputLength)
{
    if(hex.length() != outputLength * 2) {
        return false;
    }
    for(size_t i = 0; i < outputLength; ++i) {
        const int hi = hexNibble(hex[i * 2]);
        const int lo = hexNibble(hex[i * 2 + 1]);
        if(hi < 0 || lo < 0) {
            return false;
        }
        out[i] = uint8_t((hi << 4) | lo);
    }
    return true;
}

bool parseUint32Strict(const String& text, uint32_t& out)
{
    if(text.length() == 0) {
        return false;
    }
    uint64_t val = 0;
    for(size_t i = 0; i < text.length(); ++i) {
        const char c = text[i];
        if(c < '0' || c > '9') {
            return false;
        }
        val = val * 10U + uint64_t(c - '0');
        if(val > 0xFFFFFFFFULL) {
            return false;
        }
    }
    out = uint32_t(val);
    return true;
}

String getHeaderCaseInsensitive(HttpRequest& request, const char* name)
{
    const String target(name);
    for(auto hdr : request.headers) {
        if(hdr.getFieldName().equalsIgnoreCase(target)) {
            String value = hdr.value();
            value.trim();
            return value;
        }
    }
    return String();
}

void sendJson(HttpResponse& response, HttpStatus code, const String& body, bool closeConn = true)
{
    response.code = code;
    response.setContentType(MIME_JSON);
    if(closeConn) {
        response.headers[HTTP_HEADER_CONNECTION] = F("close");
    }
    response.sendString(body);
}

void sendJsonError(HttpResponse& response, HttpStatus code, const String& error, const String& detail,
                   bool rbootUpdated = false)
{
    String json;
    json.reserve(256);
    json += F("{\"ok\":false,\"error\":\"");
    json += error;
    json += F("\",\"message\":\"");
    json += detail;
    json += F("\",\"rboot_updated\":");
    json += rbootUpdated ? F("true") : F("false");
    json += '}';
    sendJson(response, code, json, true);
}

void clearContext(HttpServerConnection& connection, bool abortIfOwned)
{
    auto* ctx = static_cast<UploadContext*>(connection.userData);
    if(ctx != nullptr) {
        if(abortIfOwned && ctx->ownsSession) {
            FirmwareUpdater::abort(FirmwareUpdater::Source::Http);
            ctx->ownsSession = false;
        }
        delete ctx;
        connection.userData = nullptr;
    }
}

void handleStatus(HttpRequest& request, HttpResponse& response)
{
    if(request.method != HTTP_GET) {
        sendJsonError(response, HTTP_STATUS_METHOD_NOT_ALLOWED, F("method_not_allowed"), F("Use GET /ota/status"));
        return;
    }

    FirmwareUpdater::SlotInfo slots{};
    if(!FirmwareUpdater::querySlots(slots)) {
        sendJsonError(response, HTTP_STATUS_INTERNAL_SERVER_ERROR, F("slot_layout_invalid"),
                      F("Failed to validate rBoot partition layout"));
        return;
    }
    const auto snap = FirmwareUpdater::getSnapshot();
    const auto health = FirmwareHealth::getSnapshot();
    const bool busy = snap.updating || snap.rebootPending || health.pending || !FirmwareHealth::isReady();

    String json;
    json.reserve(420);
    json += F("{\"ok\":true,\"ota_ready\":");
    json += busy ? F("false") : F("true");
    json += F(",\"updating\":");
    json += snap.updating ? F("true") : F("false");
    json += F(",\"verified\":");
    json += snap.verified ? F("true") : F("false");
    json += F(",\"reboot_pending\":");
    json += snap.rebootPending ? F("true") : F("false");
    json += F(",\"active_source\":\"");
    json += FirmwareUpdater::sourceName(snap.source);
    json += F("\",\"active_slot\":");
    json += slots.activeSlot;
    json += F(",\"running_label\":\"");
    json += gSlotLabel;
    json += F("\",\"active_address\":\"");
    json += toHexAddress(slots.activeAddress);
    json += F("\",\"active_size\":");
    json += slots.activeSize;
    json += F(",\"target_slot\":");
    json += slots.targetSlot;
    json += F(",\"target_address\":\"");
    json += toHexAddress(slots.targetAddress);
    json += F("\",\"target_size\":");
    json += slots.targetSize;
    json += F(",\"firmware_state\":\"");
    json += FirmwareHealth::stateName();
    json += F("\",\"confirmed_slot\":");
    json += health.confirmedSlot;
    json += F(",\"confirmed_build_id\":");
    json += health.confirmedBuildId;
    json += F(",\"pending_slot\":");
    json += health.pendingSlot;
    json += F(",\"pending_build_id\":");
    json += health.pendingBuildId;
    json += F(",\"boot_attempts\":");
    json += health.bootAttempts;
    json += F(",\"last_failed_slot\":");
    json += health.lastFailedSlot;
    json += F(",\"rollback_reason\":");
    json += health.failureReason;
    json += F(",\"led_interval_ms\":");
    json += gLedIntervalMs;
    json += F(",\"ip\":\"");
    json += WifiStation.getIP().toString();
    json += F("\",\"free_heap\":");
    json += system_get_free_heap_size();
    json += F(",\"integrity\":\"sha256\",\"auth\":\"rsa2048-pkcs1v15-sha256\",\"protocol_version\":2}");

    sendJson(response, HTTP_STATUS_OK, json, true);
}

class OtaUploadResource : public HttpResource
{
public:
    OtaUploadResource()
    {
        onHeadersComplete = HttpResourceDelegate(&OtaUploadResource::handleHeadersComplete, this);
        onBody = HttpServerConnectionBodyDelegate(&OtaUploadResource::handleBodyData, this);
        onRequestComplete = HttpResourceDelegate(&OtaUploadResource::handleComplete, this);
    }

    void shutdown(HttpServerConnection& connection) override
    {
        // Called automatically when the connection closes (including interrupted Wi-Fi transfers).
        clearContext(connection, true);
    }

private:
    int handleHeadersComplete(HttpServerConnection& connection, HttpRequest& request, HttpResponse&)
    {
        clearContext(connection, true);
        auto* ctx = new UploadContext();
        connection.userData = ctx;

        if(request.method != HTTP_POST) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_METHOD_NOT_ALLOWED;
            ctx->errorMessage = F("method_not_allowed");
            return 0;
        }

        if(FirmwareUpdater::isBusy()) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_CONFLICT;
            ctx->errorMessage = F("update_busy");
            return 0;
        }

        const String contentLenStr = getHeaderCaseInsensitive(request, "Content-Length");
        uint32_t contentLen = 0;
        if(!parseUint32Strict(contentLenStr, contentLen) || contentLen == 0) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_BAD_REQUEST;
            ctx->errorMessage = F("invalid_content_length");
            return 0;
        }

        const String manifestHex = getHeaderCaseInsensitive(request, "X-Firmware-Manifest");
        const String signatureHex = getHeaderCaseInsensitive(request, "X-Firmware-Signature");
        if(!parseHex(manifestHex, ctx->manifest, sizeof(ctx->manifest)) ||
           !parseHex(signatureHex, ctx->signature, sizeof(ctx->signature))) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_BAD_REQUEST;
            ctx->errorMessage = F("missing_or_invalid_signed_manifest");
            return 0;
        }
        const uint32_t signedSize = uint32_t(ctx->manifest[45]) | (uint32_t(ctx->manifest[46]) << 8) |
                                    (uint32_t(ctx->manifest[47]) << 16) | (uint32_t(ctx->manifest[48]) << 24);
        if(contentLen != signedSize) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_BAD_REQUEST;
            ctx->errorMessage = F("content_length_does_not_match_signed_manifest");
            return 0;
        }

        FirmwareUpdater::SlotInfo slots{};
        if(!FirmwareUpdater::querySlots(slots)) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->errorMessage = F("slot_layout_invalid");
            return 0;
        }
        const auto st = FirmwareUpdater::begin(FirmwareUpdater::Source::Http, ctx->manifest, sizeof(ctx->manifest),
                                               ctx->signature, sizeof(ctx->signature), &ctx->slotInfo);
        if(st != FirmwareUpdater::Status::Ok) {
            ctx->rejected = true;
            ctx->errorCode =
                (st == FirmwareUpdater::Status::Busy) ? HTTP_STATUS_CONFLICT : HTTP_STATUS_BAD_REQUEST;
            if(st == FirmwareUpdater::Status::Busy) ctx->errorMessage = F("update_busy");
            else if(st == FirmwareUpdater::Status::AuthenticationError) ctx->errorMessage = F("rsa_authentication_failed");
            else ctx->errorMessage = F("begin_failed");
            return 0;
        }

        const auto snap = FirmwareUpdater::getSnapshot();
        memcpy(ctx->expectedHash, snap.expectedHash, sizeof(ctx->expectedHash));

        ctx->ownsSession = true;
        ctx->expectedSize = contentLen;
        Serial << F("OTA HTTP begin: active slot ") << ctx->slotInfo.activeSlot << F(" -> target slot ")
               << ctx->slotInfo.targetSlot << F(" @ ") << toHexAddress(ctx->slotInfo.targetAddress) << F(", size ")
               << contentLen << F(" bytes") << endl;
        return 0;
    }

    int handleBodyData(HttpServerConnection& connection, HttpRequest&, const char* at, int length)
    {
        auto* ctx = static_cast<UploadContext*>(connection.userData);
        if(ctx == nullptr || length <= 0) {
            return 0;
        }
        if(ctx->rejected) {
            ctx->discardedBytes += uint32_t(length);
            return (ctx->discardedBytes > MAX_DISCARD_BYTES) ? -1 : 0;
        }
        if(!ctx->ownsSession) {
            ctx->rejected = true;
            ctx->errorCode = HTTP_STATUS_CONFLICT;
            ctx->errorMessage = F("session_lost");
            return 0;
        }

        const auto st = FirmwareUpdater::writeChunk(FirmwareUpdater::Source::Http,
                                                    reinterpret_cast<const uint8_t*>(at), size_t(length));
        if(st != FirmwareUpdater::Status::Ok) {
            ctx->rejected = true;
            ctx->ownsSession = false;
            ctx->errorCode = (st == FirmwareUpdater::Status::FlashError) ? HTTP_STATUS_INTERNAL_SERVER_ERROR
                                                                         : HTTP_STATUS_BAD_REQUEST;
            ctx->errorMessage = (st == FirmwareUpdater::Status::FlashError) ? F("flash_write_failed")
                                                                            : F("invalid_firmware_image");
            Serial << F("OTA HTTP write error: ") << ctx->errorMessage << F(" at offset ") << ctx->receivedSize << endl;
            return 0;
        }
        ctx->receivedSize += uint32_t(length);
        return 0;
    }

    int handleComplete(HttpServerConnection& connection, HttpRequest&, HttpResponse& response)
    {
        auto* ctx = static_cast<UploadContext*>(connection.userData);
        if(ctx == nullptr) {
            sendJsonError(response, HTTP_STATUS_BAD_REQUEST, F("missing_context"), F("Upload state missing"));
            return 0;
        }
        if(ctx->rejected) {
            const HttpStatus code = ctx->errorCode;
            const String err = ctx->errorMessage;
            Serial << F("OTA HTTP rejected: ") << err << endl;
            clearContext(connection, true);
            sendJsonError(response, code, err, F("Firmware update rejected; active boot slot unchanged."), false);
            return 0;
        }
        if(!ctx->ownsSession || ctx->receivedSize != ctx->expectedSize) {
            Serial << F("OTA HTTP incomplete: received ") << ctx->receivedSize << F(" of ") << ctx->expectedSize
                   << endl;
            clearContext(connection, true);
            sendJsonError(response, HTTP_STATUS_BAD_REQUEST, F("incomplete_upload"),
                          F("Received byte count did not match Content-Length; boot slot unchanged."), false);
            return 0;
        }

        uint8_t actualDigest[32]{};
        const auto verifyStatus = FirmwareUpdater::verify(FirmwareUpdater::Source::Http, actualDigest);
        const String actualHex = toHexLower(actualDigest, sizeof(actualDigest));
        const String expectedHex = toHexLower(ctx->expectedHash, sizeof(ctx->expectedHash));
        if(verifyStatus != FirmwareUpdater::Status::Ok) {
            ctx->ownsSession = false;
            const uint8_t actSlot = ctx->slotInfo.activeSlot;
            const uint8_t tgtSlot = ctx->slotInfo.targetSlot;
            clearContext(connection, false);

            String json;
            json.reserve(320);
            json += F("{\"ok\":false,\"error\":\"");
            json += (verifyStatus == FirmwareUpdater::Status::VerifyError) ? F("verification_failed")
                                                                           : F("flash_finalize_failed");
            json += F("\",\"message\":\"SHA-256 or image validation failed; boot slot unchanged.\"");
            json += F(",\"expected_sha256\":\"");
            json += expectedHex;
            json += F("\",\"actual_sha256\":\"");
            json += actualHex;
            json += F("\",\"active_slot\":");
            json += actSlot;
            json += F(",\"target_slot\":");
            json += tgtSlot;
            json += F(",\"rboot_updated\":false}");

            Serial << F("OTA HTTP verification FAILED! Expected ") << expectedHex << F(", got ") << actualHex << endl;
            sendJson(response, HTTP_STATUS_UNPROCESSABLE_ENTITY, json, true);
            return 0;
        }

        const auto actStatus = FirmwareUpdater::activate(FirmwareUpdater::Source::Http, true, REBOOT_DELAY_MS);
        if(actStatus != FirmwareUpdater::Status::Ok) {
            ctx->ownsSession = false;
            clearContext(connection, false);
            sendJsonError(response, HTTP_STATUS_INTERNAL_SERVER_ERROR, F("activation_failed"),
                          F("Verified image could not be activated in rBoot config."), false);
            return 0;
        }

        const uint8_t prevSlot = ctx->slotInfo.activeSlot;
        const uint8_t newSlot = ctx->slotInfo.targetSlot;
        const uint32_t targetAddr = ctx->slotInfo.targetAddress;
        const uint32_t bytesWritten = ctx->receivedSize;
        ctx->ownsSession = false;
        clearContext(connection, false);

        String json;
        json.reserve(320);
        json += F("{\"ok\":true,\"status\":\"verified_and_rebooting\",\"previous_slot\":");
        json += prevSlot;
        json += F(",\"new_slot\":");
        json += newSlot;
        json += F(",\"target_address\":\"");
        json += toHexAddress(targetAddr);
        json += F("\",\"bytes_written\":");
        json += bytesWritten;
        json += F(",\"sha256\":\"");
        json += actualHex;
        json += F("\",\"rboot_updated\":true,\"authenticated\":true}");

        Serial << F("OTA HTTP RSA and SHA-256 verified ") << actualHex << F("; switching rBoot slot ") << prevSlot << F(" -> ")
               << newSlot << F(" and restarting...") << endl;
        sendJson(response, HTTP_STATUS_OK, json, true);
        return 0;
    }
};

void startHttpServerOnce()
{
    if(serverStarted) {
        return;
    }
    HttpServerSettings settings;
    settings.maxActiveConnections = 4;
    settings.keepAliveSeconds = 2;
    settings.useDefaultBodyParsers = false; // Do not buffer binary firmware payloads into RAM.
    settings.closeOnContentError = true;
    server.configure(settings);
    server.paths.set(F("/"), handleStatus);
    server.paths.set(F("/ota/status"), handleStatus);
    server.paths.set(F("/ota/update"), new OtaUploadResource());
    server.listen(OTA_HTTP_PORT);
    serverStarted = true;
    Serial << F("OTA HTTP server listening on port ") << OTA_HTTP_PORT
           << F(" (GET /ota/status, POST /ota/update)") << endl;
}

void attemptReconnect()
{
    if(!WifiStation.isConnected()) {
        Serial << F("Wi-Fi reconnecting...") << endl;
        WifiStation.connect();
    }
}

void onGotIP(IpAddress ip, IpAddress netmask, IpAddress gateway)
{
    FirmwareHealth::wifiConnected();
    reconnectTimer.stop();
    Serial << F("Wi-Fi connected! IP: ") << ip << F(", netmask: ") << netmask << F(", gateway: ") << gateway << endl;
    startHttpServerOnce();
}

void onDisconnect(const String& ssid, MacAddress, WifiDisconnectReason reason)
{
    FirmwareHealth::wifiDisconnected();
    // Abort any in-flight HTTP OTA session cleanly on link loss; rBoot selection is untouched.
    FirmwareUpdater::abort(FirmwareUpdater::Source::Http);
    Serial << F("Wi-Fi disconnected from '") << ssid << F("' (reason ") << int(reason) << F(": ")
           << WifiEvents.getDisconnectReasonName(reason) << F("); retrying in ") << (RECONNECT_DELAY_MS / 1000)
           << F(" s") << endl;
    reconnectTimer.initializeMs<RECONNECT_DELAY_MS>(attemptReconnect).startOnce();
}
#endif
} // namespace

bool isReady()
{
#if HAS_LOCAL_WIFI_CONFIG
    return serverStarted;
#else
    return false;
#endif
}

void begin(char slotLabel, uint32_t ledIntervalMs)
{
    gSlotLabel = slotLabel;
    gLedIntervalMs = ledIntervalMs;

#if HAS_LOCAL_WIFI_CONFIG
    if(strlen(LOCAL_WIFI_SSID) == 0) {
        Serial << F("Wi-Fi OTA disabled: LOCAL_WIFI_SSID is empty in wifi_config.local.h") << endl;
        return;
    }
    WifiEvents.onStationGotIP(onGotIP);
    WifiEvents.onStationDisconnect(onDisconnect);

    WifiAccessPoint.enable(false, false);
    WifiStation.setHostname(OTA_HOSTNAME);
    // save=false keeps credentials out of SDK flash params and avoids unnecessary flash writes on boot.
    WifiStation.config(LOCAL_WIFI_SSID, LOCAL_WIFI_PASSWORD, true, false);
    WifiStation.enable(true, false);
    Serial << F("Connecting to Wi-Fi SSID '") << LOCAL_WIFI_SSID << F("'...") << endl;
#else
    Serial << F("Wi-Fi OTA disabled: firmware/common/wifi_config.local.h not found.") << endl;
    Serial << F("Copy wifi_config.local.h.example to wifi_config.local.h to enable Wi-Fi OTA.") << endl;
#endif
}
} // namespace OtaHttpServer
