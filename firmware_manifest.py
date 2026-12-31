"""Canonical ESP8266 signed-update manifest encoding shared by host tools."""

from __future__ import annotations

import hashlib
import struct

MAGIC = b"ES12FWV1"
FORMAT_VERSION = 1
TARGET_ID = b"ESP8266EX-4M".ljust(16, b"\0")
LAYOUT_ID = b"RBOOT-AB-4M-V1".ljust(16, b"\0")
MANIFEST_SIZE = 81
SIGNATURE_SIZE = 256


def create_manifest(image: bytes, build_id: int) -> bytes:
    if not 1 <= build_id <= 0xFFFFFFFF:
        raise ValueError("build_id must be an integer from 1 to 4294967295")
    return (
        MAGIC
        + bytes((FORMAT_VERSION,))
        + TARGET_ID
        + LAYOUT_ID
        + struct.pack("<II", build_id, len(image))
        + hashlib.sha256(image).digest()
    )


def parse_manifest(data: bytes) -> tuple[int, int, bytes]:
    if len(data) != MANIFEST_SIZE:
        raise ValueError(f"manifest must be exactly {MANIFEST_SIZE} bytes")
    if data[:8] != MAGIC or data[8] != FORMAT_VERSION:
        raise ValueError("unsupported signed-manifest magic or format version")
    if data[9:25] != TARGET_ID:
        raise ValueError("manifest targets a different device")
    if data[25:41] != LAYOUT_ID:
        raise ValueError("manifest targets an incompatible flash layout")
    build_id, image_size = struct.unpack_from("<II", data, 41)
    digest = data[49:81]
    if build_id == 0 or image_size == 0:
        raise ValueError("manifest build_id and image_size must be nonzero")
    return build_id, image_size, digest
