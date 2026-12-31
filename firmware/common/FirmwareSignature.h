#pragma once

#include <stddef.h>
#include <stdint.h>

namespace FirmwareSignature
{
constexpr size_t MANIFEST_SIZE = 81;
constexpr size_t SIGNATURE_SIZE = 256;

struct Manifest {
    uint32_t buildId = 0;
    uint32_t imageSize = 0;
    uint8_t sha256[32]{};
};

// Verifies exact canonical manifest bytes with the embedded RSA-2048 public key.
bool parseAndVerify(const uint8_t* manifestBytes, size_t manifestLength, const uint8_t* signature,
                    size_t signatureLength, Manifest& parsed);
} // namespace FirmwareSignature
