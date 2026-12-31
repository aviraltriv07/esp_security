#!/usr/bin/env python3
"""Wi-Fi HTTP OTA uploader for RSA-authenticated Sming/rBoot ESP8266 firmware."""

from __future__ import annotations

import argparse
import hashlib
import http.client
import json
import socket
import sys
import time
from pathlib import Path
from typing import Any

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from firmware_manifest import parse_manifest

ROLLBACK_REASONS = {
    1: "trial boot attempts exhausted",
    2: "invalid trial image",
    3: "application health timeout",
    4: "trial application initialization failed",
    5: "Wi-Fi health check timeout",
    6: "application progress timeout",
}


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ip", help="ESP8266 IP address or hostname")
    parser.add_argument("firmware", type=Path, nargs="?", help="rBoot-compatible ESP8266 .bin image")
    parser.add_argument("--manifest", type=Path, help="signed canonical manifest (default: firmware.manifest)")
    parser.add_argument("--signature", type=Path, help="RSA signature (default: firmware.sig)")
    parser.add_argument("--port", type=int, default=80, help="HTTP OTA port on the ESP (default: 80)")
    parser.add_argument("--status-only", action="store_true", help="query /ota/status and exit without uploading")
    parser.add_argument("--timeout", type=float, default=20.0, help="connect/write timeout in seconds (default: 20)")
    parser.add_argument("--verify-timeout", type=float, default=45.0, help="timeout waiting for verify response (default: 45)")
    parser.add_argument("--reboot-timeout", type=float, default=30.0, help="seconds to wait for ESP reboot and reconnect (default: 30)")
    parser.add_argument("--chunk-size", type=int, default=1024, help="upload chunk size in bytes (default: 1024)")
    parser.add_argument("--no-wait-reboot", action="store_true", help="do not poll after activation response")
    parser.add_argument(
        "--simulate-disconnect-after",
        type=int,
        default=0,
        help="TEST ONLY: abort TCP connection after sending N bytes (for interrupted-upload test)",
    )
    args = parser.parse_args()
    if args.chunk_size <= 0 or args.chunk_size > 4096:
        parser.error("--chunk-size must be between 1 and 4096")
    if args.status_only and args.firmware is not None:
        parser.error("firmware must be omitted with --status-only")
    if not args.status_only and args.firmware is None:
        parser.error("firmware is required unless --status-only is used")
    return args


def fetch_status(host: str, port: int, timeout: float) -> dict[str, Any]:
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET", "/ota/status", headers={"Connection": "close"})
        resp = conn.getresponse()
        raw = resp.read().decode("utf-8", errors="replace")
        try:
            data = json.loads(raw)
        except json.JSONDecodeError as exc:
            raise RuntimeError(f"Invalid JSON from /ota/status (HTTP {resp.status}): {raw}") from exc
        if resp.status != 200 or not data.get("ok"):
            raise RuntimeError(f"Status request failed (HTTP {resp.status}): {data}")
        return data
    finally:
        conn.close()


def print_status(status: dict[str, Any], heading: str = "ESP OTA status") -> None:
    print(f"{heading}:")
    print(
        f"  Active slot : Slot {status.get('active_slot')} "
        f"(running image '{status.get('running_label', '?')}', LED {status.get('led_interval_ms', '?')} ms, "
        f"addr {status.get('active_address', '?')})"
    )
    print(
        f"  Target slot : Slot {status.get('target_slot')} "
        f"(auto-selected inactive slot, addr {status.get('target_address', '?')}, "
        f"capacity {status.get('target_size', '?')} bytes)"
    )
    print(
        f"  Ready       : {status.get('ota_ready')} "
        f"(updating={status.get('updating')}, reboot_pending={status.get('reboot_pending')}, "
        f"source={status.get('active_source', 'none')})"
    )
    print(
        f"  Health      : state={status.get('firmware_state', 'unknown')}, "
        f"confirmed_slot={status.get('confirmed_slot', '?')}, pending_slot={status.get('pending_slot', '?')}, "
        f"boot_attempts={status.get('boot_attempts', '?')}, "
        f"confirmed_build={status.get('confirmed_build_id', '?')}, pending_build={status.get('pending_build_id', '?')}"
    )
    if status.get("last_failed_slot", 255) != 255:
        reason = status.get("rollback_reason", "?")
        reason_text = ROLLBACK_REASONS.get(reason, "unknown") if isinstance(reason, int) else "unknown"
        print(
            f"  Last failure: slot={status.get('last_failed_slot')}, "
            f"reason={reason} ({reason_text})"
        )
    print(f"  Free heap   : {status.get('free_heap', '?')} bytes | Integrity: {status.get('integrity', '?')} | Auth: {status.get('auth', '?')}")


def validate_local_boot2_prefix(image: bytes) -> None:
    if len(image) < 25:
        raise RuntimeError(f"Firmware file is too small ({len(image)} bytes)")
    if image[0:2] != b"\xEA\x04":
        raise RuntimeError(
            "Firmware does not start with the Sming/esptool2 -boot2 header (0xEA 0x04). "
            "Refusing to upload an incompatible image."
        )


def upload_firmware(
    host: str,
    port: int,
    image: bytes,
    manifest: bytes,
    signature: bytes,
    chunk_size: int,
    write_timeout: float,
    verify_timeout: float,
    simulate_disconnect_after: int = 0,
) -> tuple[int, dict[str, Any]]:
    conn = http.client.HTTPConnection(host, port, timeout=write_timeout)
    try:
        conn.putrequest("POST", "/ota/update")
        conn.putheader("Content-Type", "application/octet-stream")
        conn.putheader("Content-Length", str(len(image)))
        conn.putheader("X-Firmware-Manifest", manifest.hex())
        conn.putheader("X-Firmware-Signature", signature.hex())
        conn.putheader("Connection", "close")
        conn.endheaders()

        sent = 0
        total = len(image)
        started = time.monotonic()
        while sent < total:
            remaining = total - sent
            n = min(chunk_size, remaining)
            if simulate_disconnect_after > 0 and sent + n >= simulate_disconnect_after:
                cut = max(0, simulate_disconnect_after - sent)
                if cut > 0:
                    conn.send(image[sent:sent + cut])
                    sent += cut
                print(f"\n[TEST] Simulating abrupt disconnect after {sent}/{total} bytes...")
                conn.close()
                raise ConnectionAbortedError(f"Simulated disconnect after {sent} of {total} bytes")
            conn.send(image[sent:sent + n])
            sent += n
            elapsed = max(time.monotonic() - started, 0.001)
            kbps = (sent / 1024.0) / elapsed
            pct = sent * 100 // total
            print(f"\rUploading: {pct:3d}% ({sent}/{total} bytes, {kbps:5.1f} KiB/s)", end="", flush=True)
        print()

        if conn.sock is not None:
            conn.sock.settimeout(verify_timeout)
        print("Waiting for ESP flash read-back SHA-256 verification...")
        resp = conn.getresponse()
        raw = resp.read().decode("utf-8", errors="replace")
        try:
            payload = json.loads(raw)
        except json.JSONDecodeError as exc:
            raise RuntimeError(f"Malformed JSON response (HTTP {resp.status}): {raw}") from exc
        return resp.status, payload
    finally:
        conn.close()


def wait_for_reboot(
    host: str,
    port: int,
    expected_slot: int,
    previous_slot: int,
    reboot_timeout: float,
) -> dict[str, Any]:
    print(f"Waiting for ESP to restart and pass trial health checks (expecting Slot {expected_slot})...")
    deadline = time.monotonic() + reboot_timeout
    time.sleep(2.0)
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        try:
            status = fetch_status(host, port, timeout=3.0)
            active = status.get("active_slot")
            if active == expected_slot and status.get("firmware_state") == "confirmed" and status.get("ota_ready"):
                return status
            if (
                active == previous_slot
                and not status.get("reboot_pending")
                and status.get("last_failed_slot") == expected_slot
                and status.get("firmware_state") in ("confirmed", "rolled_back")
            ):
                reason = status.get("rollback_reason", "unknown")
                reason_text = ROLLBACK_REASONS.get(reason, "unknown") if isinstance(reason, int) else "unknown"
                raise RuntimeError(
                    f"OTA FAILED: trial firmware in Slot {expected_slot} was rejected; "
                    f"rBoot restored confirmed Slot {previous_slot} "
                    f"(rollback reason {reason}: {reason_text})."
                )
        except (OSError, http.client.HTTPException, RuntimeError) as exc:
            if isinstance(exc, RuntimeError) and str(exc).startswith("OTA FAILED:"):
                raise
            last_err = exc
        time.sleep(1.0)
    raise TimeoutError(
        f"Timed out after {reboot_timeout:.0f}s waiting for Slot {expected_slot} to pass trial health checks at {host}:{port}"
        + (f" (last error: {last_err})" if last_err else "")
    )


def main() -> int:
    args = parse_args()

    try:
        before = fetch_status(args.ip, args.port, args.timeout)
    except (OSError, socket.timeout, http.client.HTTPException, RuntimeError) as exc:
        print(f"Failed to reach ESP OTA endpoint at http://{args.ip}:{args.port}/ota/status: {exc}", file=sys.stderr)
        return 1

    print_status(before, heading="Pre-update ESP OTA status")
    if args.status_only:
        return 0
    if before.get("protocol_version") != 2 or before.get("auth") != "rsa2048-pkcs1v15-sha256":
        print(
            "ESP is running the legacy unsigned OTA updater. Install the signed protocol-v2 bootstrap firmware "
            "using an approved targeted bootstrap method before using this uploader.",
            file=sys.stderr,
        )
        return 1

    firmware_path: Path = args.firmware
    if not firmware_path.is_file():
        print(f"Firmware file not found: {firmware_path}", file=sys.stderr)
        return 1

    image = firmware_path.read_bytes()
    actual_sha256 = hashlib.sha256(image).hexdigest()
    manifest_path = args.manifest or firmware_path.with_suffix(".manifest")
    signature_path = args.signature or firmware_path.with_suffix(".sig")
    try:
        manifest = manifest_path.read_bytes()
        signature = signature_path.read_bytes()
        build_id, signed_size, signed_digest = parse_manifest(manifest)
        if len(signature) != 256 or signed_size != len(image) or signed_digest.hex() != actual_sha256:
            raise RuntimeError("Manifest size or SHA-256 does not match the exact firmware file")
        public_path = Path(__file__).resolve().parent / "firmware" / "common" / "firmware_signing_public.pem"
        public_key = serialization.load_pem_public_key(public_path.read_bytes())
        if not isinstance(public_key, rsa.RSAPublicKey) or public_key.key_size != 2048:
            raise RuntimeError("Project public key is not RSA-2048")
        public_key.verify(signature, manifest, padding.PKCS1v15(), hashes.SHA256())
    except Exception as exc:
        print(f"Signed firmware package rejected locally: {exc}", file=sys.stderr)
        return 1

    print(f"Firmware file : {firmware_path}")
    print(f"Firmware size : {len(image)} bytes")
    print(f"File SHA-256  : {actual_sha256}")
    print(f"Build ID      : {build_id}")
    print(f"Manifest      : {manifest_path}")
    print(f"Signature     : {signature_path} (RSA-2048)")
    print("Authentication: RSA-2048 PKCS#1 v1.5/SHA-256")

    if not before.get("ota_ready"):
        print(
            f"ESP updater is busy (source={before.get('active_source')}, "
            f"updating={before.get('updating')}, reboot_pending={before.get('reboot_pending')}). "
            "Refusing to start a concurrent update.",
            file=sys.stderr,
        )
        return 1

    target_size = before.get("target_size")
    if isinstance(target_size, int) and len(image) > target_size:
        print(
            f"Firmware image ({len(image)} bytes) exceeds inactive slot capacity ({target_size} bytes).",
            file=sys.stderr,
        )
        return 1

    validate_local_boot2_prefix(image)

    previous_slot = int(before["active_slot"])
    expected_slot = int(before["target_slot"])
    print(
        f"Starting Wi-Fi OTA: Slot {previous_slot} -> Slot {expected_slot} "
        f"(ESP automatically selects inactive slot; no address sent by laptop)"
    )

    try:
        http_code, result = upload_firmware(
            host=args.ip,
            port=args.port,
            image=image,
            manifest=manifest,
            signature=signature,
            chunk_size=args.chunk_size,
            write_timeout=args.timeout,
            verify_timeout=args.verify_timeout,
            simulate_disconnect_after=args.simulate_disconnect_after,
        )
    except (OSError, socket.timeout, http.client.HTTPException, RuntimeError) as exc:
        print(f"OTA transfer failed or interrupted: {exc}", file=sys.stderr)
        print("Check /ota/status to confirm the original active slot remained unchanged.", file=sys.stderr)
        return 1

    if http_code != 200 or not result.get("ok"):
        print(f"OTA FAILED (HTTP {http_code}): {json.dumps(result, indent=2)}", file=sys.stderr)
        return 1

    print(f"Verification  : PASSED (RSA-2048 signature + read-back SHA-256 {result.get('sha256')})")
    print(
        f"rBoot updated : Slot {result.get('previous_slot')} -> Slot {result.get('new_slot')} "
        f"(address {result.get('target_address')}, {result.get('bytes_written')} bytes)"
    )

    if args.no_wait_reboot:
        print("Reboot triggered (--no-wait-reboot specified).")
        return 0

    try:
        after = wait_for_reboot(args.ip, args.port, expected_slot, previous_slot, args.reboot_timeout)
    except (OSError, TimeoutError, RuntimeError) as exc:
        print(f"Post-update reboot confirmation failed: {exc}", file=sys.stderr)
        return 1

    print_status(after, heading="Post-update ESP OTA status (HEALTH CONFIRMED)")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        print("\nUpload interrupted by user (Ctrl+C). Incomplete firmware is not activated.", file=sys.stderr)
        raise SystemExit(130)
