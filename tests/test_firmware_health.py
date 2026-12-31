"""Host-side model tests for the shared persistent trial journal and rBoot policy.

These tests do not execute ESP8266 hardware or compile the C/C++ firmware. They
exercise the on-flash record layout and expected power-loss/boot state transitions.
"""

import struct
import unittest
import zlib

MAGIC = 0x48424F54
VERSION = 2
CONFIRMED = 0
PENDING = 1
FAILED = 2
ROLLED_BACK = 3
NONE = 0xFF
MAX_ATTEMPTS = 3
REASON_ATTEMPTS = 1
REASON_BAD_IMAGE = 2
RECORD = struct.Struct("<IIBBBBBBBBI12s")


def encode(sequence, state, confirmed, pending, attempts=0, failed=NONE, reason=0):
    fields = (MAGIC, sequence, VERSION, state, confirmed, pending, attempts, failed, reason, 0)
    prefix = struct.pack("<IIBBBBBBBB", *fields)
    checksum = zlib.crc32(prefix) & 0xFFFFFFFF
    return RECORD.pack(*fields, checksum, b"\xff" * 12)


def decode(raw):
    values = RECORD.unpack(raw)
    magic, seq, version, state, confirmed, pending, attempts, failed, reason, _reserved, checksum, _pad = values
    if magic != MAGIC or version != VERSION or state not in (CONFIRMED, PENDING, FAILED, ROLLED_BACK):
        return None
    if confirmed > 1 or attempts > MAX_ATTEMPTS or (failed != NONE and failed > 1):
        return None
    if (state in (PENDING, FAILED) and (pending > 1 or pending == confirmed)) or (state in (CONFIRMED, ROLLED_BACK) and pending != NONE):
        return None
    if zlib.crc32(raw[:16]) & 0xFFFFFFFF != checksum:
        return None
    return dict(sequence=seq, state=state, confirmed=confirmed, pending=pending,
                attempts=attempts, failed=failed, reason=reason)


def boot_policy(record, selected, image_valid=True):
    """Model rBoot's pre-application policy. Returns record, slot, whether app runs."""
    if record is None:
        return record, selected, image_valid
    if record["state"] in (CONFIRMED, ROLLED_BACK, FAILED):
        if record["state"] == FAILED:
            recovered = dict(record, state=ROLLED_BACK, pending=NONE, attempts=0)
            return recovered, record["confirmed"], True
        return record, record["confirmed"], image_valid
    if selected == record["confirmed"]:
        cancelled = dict(record, state=CONFIRMED, pending=NONE, attempts=0, failed=NONE, reason=0)
        return cancelled, selected, True
    if selected != record["pending"]:
        failed = dict(record, state=ROLLED_BACK, pending=NONE, attempts=0, failed=record["pending"], reason=REASON_ATTEMPTS)
        return failed, record["confirmed"], True
    if not image_valid:
        failed = dict(record, state=ROLLED_BACK, pending=NONE, attempts=0, failed=record["pending"], reason=REASON_BAD_IMAGE)
        return failed, record["confirmed"], True
    if record["attempts"] >= MAX_ATTEMPTS:
        reason = REASON_BAD_IMAGE if not image_valid else REASON_ATTEMPTS
        failed = dict(record, state=ROLLED_BACK, pending=NONE, attempts=0, failed=record["pending"], reason=reason)
        return failed, record["confirmed"], True
    trial = dict(record, attempts=record["attempts"] + 1)
    return trial, selected, True


def commit_trial(record, slot):
    assert record["state"] == PENDING and record["pending"] == slot
    return dict(record, state=CONFIRMED, confirmed=slot, pending=NONE, attempts=0, failed=NONE, reason=0)


class FirmwareHealthTests(unittest.TestCase):
    def test_record_is_exact_layout_and_crc_protects_fields(self):
        pending = encode(8, PENDING, 0, 1, 2)
        self.assertEqual(len(pending), 32)
        self.assertEqual(decode(pending)["attempts"], 2)
        damaged = bytearray(pending)
        damaged[12] ^= 1
        self.assertIsNone(decode(bytes(damaged)))

    def test_both_slot_directions_and_confirmation(self):
        for confirmed, pending in ((0, 1), (1, 0)):
            trial = decode(encode(1, PENDING, confirmed, pending))
            attempt, booted, entered_app = boot_policy(trial, pending)
            self.assertTrue(entered_app)
            self.assertEqual(booted, pending)
            self.assertEqual(attempt["attempts"], 1)
            confirmed_record = commit_trial(attempt, pending)
            self.assertEqual(confirmed_record["confirmed"], pending)
            self.assertEqual(confirmed_record["state"], CONFIRMED)

    def test_pre_application_crashes_are_counted_and_eventually_roll_back(self):
        record = decode(encode(1, PENDING, 0, 1))
        observed = []
        for _ in range(MAX_ATTEMPTS + 1):
            record, booted, _entered = boot_policy(record, 1)
            observed.append(booted)
            if record["state"] == ROLLED_BACK:
                break
        self.assertEqual(observed, [1, 1, 1, 0])
        self.assertEqual(record["failed"], 1)
        self.assertEqual(record["reason"], REASON_ATTEMPTS)

    def test_invalid_pending_image_rolls_back_before_application(self):
        record = decode(encode(1, PENDING, 1, 0))
        record, booted, entered_app = boot_policy(record, 0, image_valid=False)
        self.assertEqual(booted, 1)
        self.assertTrue(entered_app)
        self.assertEqual(record["state"], ROLLED_BACK)
        self.assertEqual(record["reason"], REASON_BAD_IMAGE)

    def test_power_loss_before_rboot_selection_cancels_trial(self):
        record = decode(encode(1, PENDING, 0, 1))
        record, booted, _ = boot_policy(record, 0)
        self.assertEqual(booted, 0)
        self.assertEqual(record["state"], CONFIRMED)
        self.assertEqual(record["pending"], NONE)

    def test_failed_metadata_recovers_to_rolled_back_on_next_boot(self):
        record = decode(encode(9, FAILED, 1, 0, attempts=2, failed=0, reason=REASON_BAD_IMAGE))
        recovered, booted, _entered = boot_policy(record, 0)
        self.assertEqual(booted, 1)
        self.assertEqual(recovered["state"], ROLLED_BACK)
        self.assertEqual(recovered["failed"], 0)

    def test_power_loss_during_append_keeps_previous_valid_record(self):
        confirmed = encode(4, CONFIRMED, 0, NONE)
        torn_new_record = encode(5, PENDING, 0, 1, 1)[:11] + b"\x00" * 21
        self.assertIsNotNone(decode(confirmed))
        self.assertIsNone(decode(torn_new_record))
        self.assertEqual(decode(confirmed)["confirmed"], 0)

    def test_no_confirmation_and_wifi_timeout_share_attempt_fallback(self):
        record = decode(encode(1, PENDING, 1, 0))
        for _ in range(MAX_ATTEMPTS):
            record, _booted, _ = boot_policy(record, 0)
        record, booted, _ = boot_policy(record, 0)
        self.assertEqual(booted, 1)
        self.assertEqual(record["state"], ROLLED_BACK)


if __name__ == "__main__":
    unittest.main()
