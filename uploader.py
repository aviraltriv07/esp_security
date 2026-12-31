#!/usr/bin/env python3
"""Application-level framed UART updater for this project's Sming/rBoot firmware."""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import time
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from firmware_manifest import parse_manifest

try:
    import serial
    from serial.tools import list_ports
except ImportError as exc:  # pragma: no cover - user-facing setup error
    raise SystemExit("pyserial is required. Install it with: python -m pip install pyserial") from exc

REQ_MAGIC = b"\xA5\x5A"
RESP_MAGIC = b"\x5A\xA5"
CMD_QUERY, CMD_BEGIN, CMD_DATA, CMD_VERIFY, CMD_ACTIVATE = range(1, 6)
CHUNK_SIZE = 512
TIMEOUT = 3.0
RETRIES = 4
STATUS_NAMES = {0: "OK", 1: "bad request or incompatible image", 2: "update already active", 3: "flash write failed", 4: "read-back or ESP image validation failed", 5: "RSA signature authentication failed"}


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def make_frame(command: int, sequence: int, payload: bytes = b"") -> bytes:
    header = struct.pack("<BHH", command, sequence, len(payload))
    body = header + payload
    return REQ_MAGIC + body + struct.pack("<H", crc16(body))


class DeviceRejectedError(RuntimeError):
    def __init__(self, status: int, message: str) -> None:
        super().__init__(message)
        self.status = status


def read_response(port: serial.Serial, expected_command: int, expected_sequence: int) -> bytes:
    deadline = time.monotonic() + TIMEOUT
    buf = bytearray()
    while time.monotonic() < deadline:
        chunk = port.read(max(1, port.in_waiting))
        if chunk:
            buf.extend(chunk)
        while len(buf) >= 2:
            start = buf.find(RESP_MAGIC)
            if start < 0:
                del buf[:-1]
                break
            if start:
                del buf[:start]
            if len(buf) < 9:
                break
            command, sequence, length = struct.unpack_from("<BHH", buf, 2)
            if length > 520:
                del buf[0]
                continue
            total = 9 + length
            if len(buf) < total:
                break
            frame = bytes(buf[:total])
            del buf[:total]
            body = frame[2:-2]
            received_crc = struct.unpack_from("<H", frame, total - 2)[0]
            if crc16(body) != received_crc:
                continue
            if command == (expected_command | 0x80) and sequence == expected_sequence:
                payload = frame[7:-2]
                if not payload:
                    raise RuntimeError("Malformed device response: missing status")
                status = payload[0]
                if status:
                    raise DeviceRejectedError(
                        status, f"Device rejected command: {STATUS_NAMES.get(status, f'status {status}')}"
                    )
                return payload[1:]
        time.sleep(0.01)
    raise TimeoutError(f"Timed out waiting for response to command {expected_command}, sequence {expected_sequence}")


def exchange(port: serial.Serial, command: int, sequence: int, payload: bytes = b"") -> bytes:
    frame = make_frame(command, sequence, payload)
    for attempt in range(1, RETRIES + 1):
        port.write(frame)
        port.flush()
        try:
            return read_response(port, command, sequence)
        except TimeoutError:
            if attempt == RETRIES:
                raise
        except DeviceRejectedError as exc:
            # Retry transient UART CRC glitches on CMD_DATA; firmware keeps receivedSize unchanged on CRC errors.
            if command == CMD_DATA and exc.status == 1 and attempt < RETRIES:
                time.sleep(0.05)
                port.reset_input_buffer()
                continue
            raise
    raise AssertionError("unreachable")


def open_port(name: str) -> serial.Serial:
    port = serial.Serial(port=None, baudrate=115200, timeout=0.1, write_timeout=3)
    port.dtr = False
    port.rts = False
    port.port = name
    port.open()
    # Keep control lines inactive; this is the application protocol, not ROM download mode.
    time.sleep(0.15)
    port.reset_input_buffer()
    return port


def query(port: serial.Serial) -> tuple[int, int, int, int]:
    reply = exchange(port, CMD_QUERY, 1)
    if len(reply) == 10:
        raise RuntimeError("ESP is running the legacy unsigned UART updater (protocol v1); install the signed protocol-v2 bootstrap firmware first")
    if len(reply) != 11 or reply[0] != 2:
        raise RuntimeError(f"Malformed slot query reply ({len(reply)} bytes)")
    active, inactive, address, maximum = struct.unpack("<BBII", reply[1:])
    if active not in (0, 1) or inactive != 1 - active or maximum == 0:
        raise RuntimeError("Device returned an invalid rBoot slot layout")
    return active, inactive, address, maximum


def locate_device(requested: str | None) -> serial.Serial:
    names = [requested] if requested else [
        p.device for p in list_ports.comports() if p.vid is not None and p.pid is not None
    ]
    if not names:
        raise RuntimeError("No USB serial ports found. Connect the ESP or pass --port COMx.")
    failures = []
    for name in names:
        try:
            port = open_port(name)
            try:
                info = query(port)
                print(f"Connected on {name}; active Slot {info[0]}, inactive Slot {info[1]}.")
                return port
            except Exception:
                port.close()
                raise
        except Exception as exc:
            failures.append(f"{name}: {exc}")
    raise RuntimeError("Could not find an ESP application running the updater protocol. " + "; ".join(failures))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path, nargs="?", help="rBoot-compatible ESP8266 application .bin")
    parser.add_argument("--manifest", type=Path, help="signed manifest (default: firmware.manifest)")
    parser.add_argument("--signature", type=Path, help="RSA signature (default: firmware.sig)")
    parser.add_argument("--port", help="serial port (for example COMx); otherwise probe USB serial ports")
    parser.add_argument("--query-only", action="store_true", help="query the running updater and exit without uploading")
    args = parser.parse_args()
    if args.query_only:
        if args.firmware is not None:
            parser.error("firmware must be omitted with --query-only")
        image = None
        digest = None
    else:
        if args.firmware is None:
            parser.error("firmware is required unless --query-only is used")
        if not args.firmware.is_file():
            raise RuntimeError(f"Firmware file does not exist: {args.firmware}")
        image = args.firmware.read_bytes()
        digest = hashlib.sha256(image).digest()
        manifest_path = args.manifest or args.firmware.with_suffix(".manifest")
        signature_path = args.signature or args.firmware.with_suffix(".sig")
        manifest = manifest_path.read_bytes()
        signature = signature_path.read_bytes()
        build_id, signed_size, signed_digest = parse_manifest(manifest)
        if len(signature) != 256 or signed_size != len(image) or signed_digest != digest:
            raise RuntimeError("Signed manifest size/digest does not match the firmware file")
        public_path = Path(__file__).resolve().parent / "firmware" / "common" / "firmware_signing_public.pem"
        public_key = serialization.load_pem_public_key(public_path.read_bytes())
        if not isinstance(public_key, rsa.RSAPublicKey) or public_key.key_size != 2048:
            raise RuntimeError("Project public key is not RSA-2048")
        public_key.verify(signature, manifest, padding.PKCS1v15(), hashes.SHA256())
        print(f"Firmware: {args.firmware} ({len(image)} bytes); SHA-256: {digest.hex()}")
        print(f"Build ID: {build_id}; manifest: {manifest_path}; RSA-2048 signature: {signature_path}")

    port = locate_device(args.port)
    try:
        active, inactive, address, maximum = query(port)
        print(f"rBoot layout: active Slot {active}; inactive Slot {inactive}; inactive base 0x{address:06X}; capacity {maximum} bytes.")
        if args.query_only:
            return 0
        if image is None or digest is None:
            raise AssertionError("Firmware image missing after argument validation")
        if len(image) > maximum:
            raise RuntimeError(f"Firmware is too large for the inactive slot ({len(image)} > {maximum} bytes)")

        sequence = 2
        exchange(port, CMD_BEGIN, sequence, manifest + signature)
        sequence += 1
        for offset in range(0, len(image), CHUNK_SIZE):
            chunk = image[offset:offset + CHUNK_SIZE]
            exchange(port, CMD_DATA, sequence, struct.pack("<I", offset) + chunk)
            sequence = (sequence + 1) & 0xFFFF
            print(f"\rUpload: {min(offset + len(chunk), len(image)) * 100 // len(image):3d}%", end="", flush=True)
        print()
        readback_hash = exchange(port, CMD_VERIFY, sequence)
        sequence += 1
        if readback_hash != digest:
            raise RuntimeError("ESP read-back SHA-256 does not match the host file")
        print(f"Read-back SHA-256 verified: {readback_hash.hex()}")
        # Activation may restart the MCU before an ACK reaches the host. Send once, then
        # determine success by reconnecting and querying the running slot.
        port.write(make_frame(CMD_ACTIVATE, sequence))
        port.flush()
        try:
            read_response(port, CMD_ACTIVATE, sequence)
        except TimeoutError:
            pass
        print("Verified image selected; waiting for restart...")
        port.close()
        time.sleep(2.0)
        port = open_port(args.port or port.port)
        active_after, inactive_after, address_after, _ = query(port)
        if active_after != inactive:
            raise RuntimeError(f"Restart completed but Slot {active_after} is active; expected Slot {inactive}")
        print(f"Confirmed after reboot: Slot {active_after} active; Slot {inactive_after} inactive at 0x{address_after:06X}.")
        return 0
    finally:
        if port and port.is_open:
            port.close()


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, TimeoutError) as exc:
        print(f"Updater error: {exc}", file=sys.stderr)
        raise SystemExit(1)
