#include "FirmwareSignature.h"

#include "FirmwarePublicKey.h"

#include <Crypto/Sha2.h>

#define MBEDTLS_CONFIG_FILE "config_esp.h"
#include <mbedtls/pk.h>

#include <string.h>

namespace FirmwareSignature
{
namespace
{
constexpr uint8_t MANIFEST_MAGIC[8] = {'E', 'S', '1', '2', 'F', 'W', 'V', '1'};
constexpr uint8_t MANIFEST_FORMAT = 1;
constexpr char TARGET_ID[16] = "ESP8266EX-4M";
constexpr char LAYOUT_ID[16] = "RBOOT-AB-4M-V1";
constexpr size_t BUILD_ID_OFFSET = 41;
constexpr size_t IMAGE_SIZE_OFFSET = 45;
constexpr size_t HASH_OFFSET = 49;

uint32_t read32le(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
} // namespace

bool parseAndVerify(const uint8_t* manifestBytes, size_t manifestLength, const uint8_t* signature,
                    size_t signatureLength, Manifest& parsed)
{
    if(manifestBytes == nullptr || signature == nullptr || manifestLength != MANIFEST_SIZE ||
       signatureLength != SIGNATURE_SIZE || memcmp(manifestBytes, MANIFEST_MAGIC, sizeof(MANIFEST_MAGIC)) != 0 ||
       manifestBytes[8] != MANIFEST_FORMAT || memcmp(manifestBytes + 9, TARGET_ID, sizeof(TARGET_ID)) != 0 ||
       memcmp(manifestBytes + 25, LAYOUT_ID, sizeof(LAYOUT_ID)) != 0) {
        return false;
    }

    parsed.buildId = read32le(manifestBytes + BUILD_ID_OFFSET);
    parsed.imageSize = read32le(manifestBytes + IMAGE_SIZE_OFFSET);
    memcpy(parsed.sha256, manifestBytes + HASH_OFFSET, sizeof(parsed.sha256));
    if(parsed.buildId == 0 || parsed.imageSize == 0) {
        return false;
    }

    Crypto::Sha256 manifestHash;
    manifestHash.update(manifestBytes, manifestLength);
    const auto digest = manifestHash.getHash();

    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    const int parseResult = mbedtls_pk_parse_public_key(
        &key, FIRMWARE_SIGNING_PUBLIC_KEY_PEM, sizeof(FIRMWARE_SIGNING_PUBLIC_KEY_PEM));
    const bool keyOk = parseResult == 0 && mbedtls_pk_get_type(&key) == MBEDTLS_PK_RSA &&
                       mbedtls_pk_get_bitlen(&key) == 2048;
    const int verifyResult = keyOk ? mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest.data(), digest.size(),
                                                       signature, signatureLength)
                                   : -1;
    mbedtls_pk_free(&key);
    return keyOk && verifyResult == 0;
}
} // namespace FirmwareSignature
