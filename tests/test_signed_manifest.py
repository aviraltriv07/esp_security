"""Host-side RSA manifest rejection tests; no ESP hardware is involved."""

from __future__ import annotations

import unittest

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

from firmware_manifest import create_manifest, parse_manifest


class SignedManifestTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        cls.other_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        cls.image = b"test image bytes for manifest signing"
        cls.manifest = create_manifest(cls.image, 0x20261224)
        cls.signature = cls.key.sign(cls.manifest, padding.PKCS1v15(), hashes.SHA256())

    def verify(self, manifest: bytes, signature: bytes, image: bytes) -> None:
        build_id, size, digest = parse_manifest(manifest)
        self.assertEqual(size, len(image))
        import hashlib
        self.assertEqual(digest, hashlib.sha256(image).digest())
        self.key.public_key().verify(signature, manifest, padding.PKCS1v15(), hashes.SHA256())

    def test_valid_firmware_manifest_signature(self):
        self.verify(self.manifest, self.signature, self.image)

    def test_modified_firmware_digest_is_rejected(self):
        with self.assertRaises(AssertionError):
            self.verify(self.manifest, self.signature, self.image + b"!")

    def test_modified_manifest_is_rejected(self):
        damaged = bytearray(self.manifest)
        damaged[41] ^= 1
        with self.assertRaises(Exception):
            self.verify(bytes(damaged), self.signature, self.image)

    def test_validly_signed_manifest_with_wrong_firmware_digest_is_rejected(self):
        damaged = bytearray(self.manifest)
        damaged[49] ^= 1
        signed_wrong_digest = self.key.sign(bytes(damaged), padding.PKCS1v15(), hashes.SHA256())
        with self.assertRaises(AssertionError):
            self.verify(bytes(damaged), signed_wrong_digest, self.image)

    def test_wrong_signing_key_is_rejected(self):
        wrong_signature = self.other_key.sign(self.manifest, padding.PKCS1v15(), hashes.SHA256())
        with self.assertRaises(Exception):
            self.verify(self.manifest, wrong_signature, self.image)

    def test_missing_or_truncated_signature_is_rejected(self):
        for signature in (b"", self.signature[:-1]):
            with self.assertRaises(Exception):
                self.verify(self.manifest, signature, self.image)

    def test_manifest_wrong_size_and_truncated_image_are_rejected(self):
        with self.assertRaises(ValueError):
            parse_manifest(self.manifest[:-1])
        with self.assertRaises(ValueError):
            parse_manifest(b"")
        with self.assertRaises(AssertionError):
            self.verify(self.manifest, self.signature, self.image[:-1])


if __name__ == "__main__":
    unittest.main()
