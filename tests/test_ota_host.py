#!/usr/bin/env python3
"""Host-side software tests for ota_uploader.py, uploader.py, and built rBoot images.

These are SOFTWARE-ONLY tests using a local mock HTTP OTA server.
They do NOT claim or substitute for actual ESP8266 hardware tests.
"""

from __future__ import annotations

import hashlib
import http.server
import json
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding
from firmware_manifest import create_manifest, parse_manifest

ROOT = Path(__file__).resolve().parent.parent
SLOT_A_BIN = ROOT / "firmware" / "slot_a" / "out" / "Esp8266" / "debug" / "firmware" / "rom0.bin"
SLOT_B_BIN = ROOT / "firmware" / "slot_b" / "out" / "Esp8266" / "debug" / "firmware" / "rom1.bin"
OTA_UPLOADER = ROOT / "ota_uploader.py"
UART_UPLOADER = ROOT / "uploader.py"
SLOT_CAPACITY = 0xF8000  # 992 KiB from hwconfig.mk
SLOT_ADDR = {0: 0x002000, 1: 0x102000}
DEV_PRIVATE_KEY = ROOT / "keys" / "dev_firmware_signing_private.pem"


def validate_boot2_image(image: bytes) -> dict[str, int]:
    """Mirror of FirmwareUpdater::validateImageAt() for host-side checking."""
    if len(image) < 16 + 9 or image[0:2] != b"\xEA\x04":
        raise ValueError("Missing esptool2 -boot2 magic (0xEA 0x04)")
    irom_len = struct.unpack_from("<I", image, 12)[0]
    pos = 16 + irom_len
    if irom_len == 0 or pos + 8 > len(image):
        raise ValueError(f"Invalid irom length {irom_len}")
    std_magic, seg_count = image[pos], image[pos + 1]
    if std_magic != 0xE9 or seg_count == 0 or seg_count > 16:
        raise ValueError(f"Invalid standard image header magic=0x{std_magic:02X}, segments={seg_count}")
    pos += 8
    checksum = 0xEF
    for _ in range(seg_count):
        if pos + 8 > len(image):
            raise ValueError("Truncated segment header")
        seg_len = struct.unpack_from("<I", image, pos + 4)[0]
        pos += 8
        if seg_len == 0 or seg_len > len(image) - pos:
            raise ValueError(f"Invalid segment length {seg_len}")
        for b in image[pos : pos + seg_len]:
            checksum ^= b
        pos += seg_len
    checksum_pos = ((pos + 16) & ~15) - 1
    if checksum_pos >= len(image):
        raise ValueError("Checksum byte out of bounds")
    stored = image[checksum_pos]
    if stored != checksum:
        raise ValueError(f"Checksum mismatch: stored=0x{stored:02X}, calculated=0x{checksum:02X}")
    return {"irom_len": irom_len, "segments": seg_count, "checksum": stored}


class MockEspState:
    def __init__(self, initial_slot: int = 0) -> None:
        self.lock = threading.Lock()
        self.active_slot = initial_slot
        self.updating = False
        self.reboot_pending = False
        self.active_source = "none"
        self.target_size = SLOT_CAPACITY
        self.last_request_headers: dict[str, str] = {}
        self.last_request_path: str = ""
        self.aborted_count = 0
        self.slot_images: dict[int, bytes] = {}
        self.rboot_changes: list[tuple[int, int]] = []

    def running_label(self) -> str:
        return "A" if self.active_slot == 0 else "B"

    def led_interval_ms(self) -> int:
        return 100 if self.active_slot == 0 else 1000

    def status_json(self) -> dict:
        with self.lock:
            target = 1 - self.active_slot
            busy = self.updating or self.reboot_pending
            return {
                "ok": True,
                "ota_ready": not busy,
                "updating": self.updating,
                "verified": False,
                "reboot_pending": self.reboot_pending,
                "firmware_state": "pending" if self.reboot_pending else "confirmed",
                "active_source": self.active_source,
                "active_slot": self.active_slot,
                "running_label": self.running_label(),
                "active_address": f"0x{SLOT_ADDR[self.active_slot]:06X}",
                "active_size": SLOT_CAPACITY,
                "target_slot": target,
                "target_address": f"0x{SLOT_ADDR[target]:06X}",
                "target_size": self.target_size,
                "led_interval_ms": self.led_interval_ms(),
                "ip": "127.0.0.1",
                "free_heap": 45000,
                "integrity": "sha256",
                "auth": "rsa2048-pkcs1v15-sha256",
                "protocol_version": 2,
            }


def make_handler(state: MockEspState):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, format: str, *args) -> None:  # noqa: A002
            pass

        def _send_json(self, code: int, payload: dict) -> None:
            raw = json.dumps(payload).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self) -> None:
            if self.path in ("/", "/ota/status"):
                self._send_json(200, state.status_json())
                return
            self._send_json(404, {"ok": False, "error": "not_found"})

        def do_POST(self) -> None:
            if self.path != "/ota/update":
                self._send_json(404, {"ok": False, "error": "not_found"})
                return

            with state.lock:
                state.last_request_path = self.path
                state.last_request_headers = {k.lower(): v for k, v in self.headers.items()}
                if state.updating or state.reboot_pending:
                    self._send_json(409, {"ok": False, "error": "update_busy", "rboot_updated": False})
                    return
                cl_str = self.headers.get("Content-Length", "")
                if not cl_str.isdigit() or int(cl_str) == 0:
                    self._send_json(400, {"ok": False, "error": "invalid_content_length", "rboot_updated": False})
                    return
                content_len = int(cl_str)
                try:
                    manifest = bytes.fromhex(self.headers.get("X-Firmware-Manifest", ""))
                    signature = bytes.fromhex(self.headers.get("X-Firmware-Signature", ""))
                    _, signed_size, signed_digest = parse_manifest(manifest)
                    if signed_size != content_len or len(signature) != 256:
                        raise ValueError("size or signature length mismatch")
                    pubpath = ROOT / "firmware" / "common" / "firmware_signing_public.pem"
                    public_key = serialization.load_pem_public_key(pubpath.read_bytes())
                    public_key.verify(signature, manifest, padding.PKCS1v15(), hashes.SHA256())
                    expected_hex = signed_digest.hex()
                except Exception:
                    self._send_json(400, {"ok": False, "error": "authentication_failed", "rboot_updated": False})
                    return
                if content_len > state.target_size:
                    self._send_json(413, {"ok": False, "error": "image_too_large", "rboot_updated": False})
                    return
                prev_slot = state.active_slot
                target_slot = 1 - prev_slot
                state.updating = True
                state.active_source = "http"

            received = bytearray()
            try:
                while len(received) < content_len:
                    chunk = self.rfile.read(min(4096, content_len - len(received)))
                    if not chunk:
                        break
                    received.extend(chunk)
            except OSError:
                pass

            if len(received) != content_len:
                with state.lock:
                    state.updating = False
                    state.active_source = "none"
                    state.aborted_count += 1
                try:
                    self._send_json(400, {"ok": False, "error": "incomplete_upload", "rboot_updated": False})
                except OSError:
                    pass
                return

            actual_hex = hashlib.sha256(received).hexdigest()
            try:
                validate_boot2_image(bytes(received))
                valid_image = True
            except ValueError:
                valid_image = False

            if actual_hex != expected_hex or not valid_image:
                with state.lock:
                    state.updating = False
                    state.active_source = "none"
                self._send_json(
                    422,
                    {
                        "ok": False,
                        "error": "verification_failed",
                        "expected_sha256": expected_hex,
                        "actual_sha256": actual_hex,
                        "active_slot": prev_slot,
                        "target_slot": target_slot,
                        "rboot_updated": False,
                    },
                )
                return

            with state.lock:
                state.slot_images[target_slot] = bytes(received)
                state.updating = False
                state.active_source = "none"
                state.reboot_pending = True
                state.rboot_changes.append((prev_slot, target_slot))

            def finish_reboot() -> None:
                with state.lock:
                    state.active_slot = target_slot
                    state.reboot_pending = False

            threading.Timer(0.25, finish_reboot).start()
            self._send_json(
                200,
                {
                    "ok": True,
                    "status": "verified_and_rebooting",
                    "previous_slot": prev_slot,
                    "new_slot": target_slot,
                    "target_address": f"0x{SLOT_ADDR[target_slot]:06X}",
                    "bytes_written": len(received),
                    "sha256": actual_hex,
                    "rboot_updated": True,
                    "authenticated": True,
                },
            )

    return Handler


class OtaHostTests(unittest.TestCase):
    def setUp(self) -> None:
        self.state = MockEspState(initial_slot=0)
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.state))
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.server.shutdown()
        self.server.server_close()

    def run_uploader(self, *args: str) -> subprocess.CompletedProcess[str]:
        if args and args[0].lower().endswith(".bin"):
            image_path = Path(args[0])
            image = image_path.read_bytes()
            private = serialization.load_pem_private_key(DEV_PRIVATE_KEY.read_bytes(), password=None)
            manifest = create_manifest(image, 0x20261224)
            signature = private.sign(manifest, padding.PKCS1v15(), hashes.SHA256())
            image_path.with_suffix(".manifest").write_bytes(manifest)
            image_path.with_suffix(".sig").write_bytes(signature)
        return subprocess.run(
            [sys.executable, str(OTA_UPLOADER), "127.0.0.1", "--port", str(self.port), *args],
            capture_output=True,
            text=True,
            timeout=30,
        )

    def test_built_images_are_valid_boot2(self) -> None:
        for path in (SLOT_A_BIN, SLOT_B_BIN):
            self.assertTrue(path.is_file(), f"Missing built firmware: {path}")
            data = path.read_bytes()
            self.assertLessEqual((len(data) + 3) & ~3, SLOT_CAPACITY)
            info = validate_boot2_image(data)
            self.assertGreater(info["irom_len"], 0)
            self.assertGreater(info["segments"], 0)

    def test_1_slot_a_to_b(self) -> None:
        res = self.run_uploader(str(SLOT_B_BIN))
        self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
        self.assertEqual(self.state.active_slot, 1)
        self.assertEqual(self.state.rboot_changes, [(0, 1)])
        # Ensure laptop never sent destination address or slot selector headers/query params.
        self.assertEqual(self.state.last_request_path, "/ota/update")
        for forbidden in ("x-target-address", "x-target-slot", "x-flash-address"):
            self.assertNotIn(forbidden, self.state.last_request_headers)

    def test_2_slot_b_to_a(self) -> None:
        self.state.active_slot = 1
        res = self.run_uploader(str(SLOT_A_BIN))
        self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
        self.assertEqual(self.state.active_slot, 0)
        self.assertEqual(self.state.rboot_changes, [(1, 0)])

    def test_3_incorrect_hash_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bad_image = Path(temp_dir) / "tampered.bin"
            original = SLOT_B_BIN.read_bytes()
            bad_image.write_bytes(original)
            private = serialization.load_pem_private_key(DEV_PRIVATE_KEY.read_bytes(), password=None)
            manifest = create_manifest(original, 0x20261224)
            bad_image.with_suffix(".manifest").write_bytes(manifest)
            bad_image.with_suffix(".sig").write_bytes(private.sign(manifest, padding.PKCS1v15(), hashes.SHA256()))
            bad_image.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            res = subprocess.run(
                [sys.executable, str(OTA_UPLOADER), "127.0.0.1", "--port", str(self.port), str(bad_image)],
                capture_output=True, text=True, timeout=30,
            )
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(self.state.active_slot, 0)
        self.assertEqual(self.state.rboot_changes, [])
        self.assertIn("Signed firmware package rejected locally", res.stderr)

    def test_4_interrupted_upload_keeps_active_slot(self) -> None:
        res = self.run_uploader(str(SLOT_B_BIN), "--simulate-disconnect-after", "4096")
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(self.state.active_slot, 0)
        self.assertEqual(self.state.rboot_changes, [])
        # Wait briefly for server read EOF cleanup.
        threading.Event().wait(0.2)
        status = self.state.status_json()
        self.assertTrue(status["ota_ready"])
        self.assertFalse(status["updating"])

    def test_5_consecutive_updates(self) -> None:
        for expected_slot, fw in [(1, SLOT_B_BIN), (0, SLOT_A_BIN), (1, SLOT_B_BIN)]:
            res = self.run_uploader(str(fw))
            self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
            self.assertEqual(self.state.active_slot, expected_slot)
        self.assertEqual(self.state.rboot_changes, [(0, 1), (1, 0), (0, 1)])

    def test_oversized_firmware_rejected(self) -> None:
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
            tmp.write(b"\xEA\x04" + b"\x00" * (SLOT_CAPACITY + 16))
            tmp_path = Path(tmp.name)
        try:
            res = self.run_uploader(str(tmp_path))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("exceeds inactive slot capacity", res.stderr)
            self.assertEqual(self.state.rboot_changes, [])
        finally:
            tmp_path.unlink(missing_ok=True)

    def test_busy_session_rejected(self) -> None:
        with state_busy(self.state):
            res = self.run_uploader(str(SLOT_B_BIN))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("busy", res.stderr.lower())
            self.assertEqual(self.state.rboot_changes, [])

    def test_non_boot2_firmware_rejected(self) -> None:
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
            tmp.write(b"NOT_A_VALID_ESP_FIRMWARE_IMAGE" * 4)
            tmp_path = Path(tmp.name)
        try:
            res = self.run_uploader(str(tmp_path))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("0xEA 0x04", res.stderr)
            self.assertEqual(self.state.rboot_changes, [])
        finally:
            tmp_path.unlink(missing_ok=True)

    def test_uart_uploader_crc_and_cli_preserved(self) -> None:
        sys.path.insert(0, str(ROOT))
        try:
            import uploader  # noqa: PLC0415

            self.assertEqual(uploader.crc16(b"123456789"), 0x29B1)
            frame = uploader.make_frame(uploader.CMD_QUERY, 1)
            self.assertEqual(frame[:2], uploader.REQ_MAGIC)
        finally:
            sys.path.remove(str(ROOT))
        res = subprocess.run([sys.executable, str(UART_UPLOADER), "--help"], capture_output=True, text=True, timeout=10)
        self.assertEqual(res.returncode, 0)


class state_busy:
    def __init__(self, state: MockEspState) -> None:
        self.state = state

    def __enter__(self) -> None:
        with self.state.lock:
            self.state.updating = True
            self.state.active_source = "uart"

    def __exit__(self, *args) -> None:
        with self.state.lock:
            self.state.updating = False
            self.state.active_source = "none"


if __name__ == "__main__":
    unittest.main(verbosity=2)
