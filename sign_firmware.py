#!/usr/bin/env python3
"""Create canonical manifest and RSASSA-PKCS1-v1_5/SHA-256 signature files."""

from __future__ import annotations

import argparse
import getpass
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

from firmware_manifest import create_manifest, parse_manifest


def load_private_key(path: Path):
    pem = path.read_bytes()
    try:
        return serialization.load_pem_private_key(pem, password=None)
    except TypeError:
        password = getpass.getpass("Private-key passphrase: ").encode("utf-8")
        return serialization.load_pem_private_key(pem, password=password)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path, help="built ESP8266 -boot2 .bin")
    parser.add_argument("--private-key", type=Path, required=True)
    parser.add_argument("--build-id", type=int, required=True, help="nonzero unsigned 32-bit build/version identifier")
    parser.add_argument("--manifest", type=Path, help="manifest output (default: firmware with .manifest suffix)")
    parser.add_argument("--signature", type=Path, help="signature output (default: firmware with .sig suffix)")
    args = parser.parse_args()

    image = args.firmware.read_bytes()
    manifest = create_manifest(image, args.build_id)
    _, signed_size, _ = parse_manifest(manifest)
    if signed_size != len(image):
        raise RuntimeError("internal manifest size mismatch")

    private = load_private_key(args.private_key)
    if not isinstance(private, rsa.RSAPrivateKey) or private.key_size != 2048:
        raise ValueError("signing key must be RSA-2048")
    signature = private.sign(manifest, padding.PKCS1v15(), hashes.SHA256())
    if len(signature) != 256:
        raise RuntimeError("unexpected RSA-2048 signature length")

    manifest_path = args.manifest or args.firmware.with_suffix(".manifest")
    signature_path = args.signature or args.firmware.with_suffix(".sig")
    manifest_path.write_bytes(manifest)
    signature_path.write_bytes(signature)
    print(f"Firmware:  {args.firmware} ({len(image)} bytes)")
    print(f"Build ID:  {args.build_id}")
    print(f"Manifest:  {manifest_path} ({len(manifest)} canonical bytes)")
    print(f"Signature: {signature_path} ({len(signature)} bytes, RSA-2048 PKCS#1 v1.5 SHA-256)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
