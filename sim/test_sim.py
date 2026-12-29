#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Tests of the simulator itself: the wire rules, the simulated ECU and the TCP server.

These check that the simulator does what docs/opcom-protocol.md says. They say nothing about the
driver; tests/run_tests.py and tools/test_app.py do that.
"""

import os
import socket
import struct
import sys
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from opcom_sim import FLEET, OBD_PIDS, SECURITY_SEED, Adapter, EcuStub, RunningServer, build_fleet, frame_bytes, read_frame  # noqa: E402


def adapter_with_sink(**options):
    adapter = Adapter(**options)
    out = bytearray()
    adapter.attach(out.extend)
    return adapter, out


def feed(adapter, data):
    """Write bytes the way the driver does, one byte per write. A longer write is a burst to the cable."""
    for byte in data:
        adapter.receive(bytes([byte]))


def set_slot(adapter, slot, can_id):
    """Send 83 <slot> <id u32 LE> to the adapter, as the driver does."""
    feed(adapter, frame_bytes([0x83, slot] + list(struct.pack("<I", can_id))))


def program_hs_filter(adapter):
    """The driver's HS-CAN sequence: 82 02, eight 83 slots (masks 7FF, six filters 7E8 to 7ED), 82 01."""
    feed(adapter, frame_bytes([0x82, 0x02]))
    for slot, value in zip(range(1, 9), [0x7FF, 0x7FF, 0x7E8, 0x7E9, 0x7EA, 0x7EB, 0x7EC, 0x7ED]):
        set_slot(adapter, slot, value)
    feed(adapter, frame_bytes([0x82, 0x01]))


def receive_frame(can_id, data):
    """The 91 frame the adapter sends for a bus frame, big-endian ID."""
    return frame_bytes([0x91, 0x00, 0x00, (can_id >> 8) & 0xFF, can_id & 0xFF, len(data)] + list(data))


class FramingTests(unittest.TestCase):
    def test_reply_to_firmware_version_request(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0xAA]))
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))

    def test_documented_example_reply(self):
        # docs/opcom-protocol.md: command 74 is sent as 01 00 74 75 and answered 03 00 B4 75 00 2C.
        adapter, out = adapter_with_sink()
        feed(adapter, bytes.fromhex("01 00 74 75"))
        self.assertEqual(bytes(out), bytes.fromhex("03 00 B4 75 00 2C"))

    def test_bad_checksum_is_counted_and_reported(self):
        # The cable answers a damaged frame 7F 7F 00 with length framing (docs/opcom-protocol.md, Framing).
        adapter, out = adapter_with_sink()
        feed(adapter, bytes([0x01, 0x00, 0x74, 0x00]))
        self.assertEqual(adapter.bad_frames, 1)
        self.assertEqual(bytes(out), frame_bytes([0x7F, 0x7F, 0x00]))

    def test_split_frame_waits_for_the_rest(self):
        adapter, out = adapter_with_sink()
        frame = frame_bytes([0xAA])
        feed(adapter, frame[:3])
        self.assertEqual(bytes(out), b"")
        feed(adapter, frame[3:])
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))

    def test_payload_only_checksum_mode(self):
        adapter, out = adapter_with_sink(checksum_with_length=False)
        payload = [0xAA]
        adapter.receive(bytes([0, 0]) + bytes(payload) + bytes([sum(payload) & 0xFF]))
        self.assertEqual(bytes(out), b"")  # no length: nothing is taken until the line goes quiet
        adapter.end_of_burst()
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))

    def test_payload_only_damaged_frame_is_reported_7f_7f_7f(self):
        adapter, out = adapter_with_sink(checksum_with_length=False)
        adapter.receive(bytes([0, 0, 0xAA, 0x00]))  # checksum should be AA
        adapter.end_of_burst()
        self.assertEqual(adapter.bad_frames, 1)
        self.assertEqual(bytes(out), frame_bytes([0x7F, 0x7F, 0x7F]))

    def test_silent_adapter_sends_nothing(self):
        adapter, out = adapter_with_sink(silent=True)
        feed(adapter, frame_bytes([0xAA]))
        self.assertEqual(bytes(out), b"")
        self.assertEqual(adapter.commands, [bytes([0xAA])])

    def test_unknown_command_is_unsupported(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x55]))
        self.assertEqual(bytes(out), frame_bytes([0x7F, 0x55, 0x12]))

    def test_mode_request_is_answered_like_the_cable_unless_told_otherwise(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x82, 0x01]))
        self.assertEqual(bytes(out), frame_bytes([0xC2, 0x01, 0x00]))
        adapter, out = adapter_with_sink(answer_mode_requests=False)
        feed(adapter, frame_bytes([0x82, 0x01]))
        self.assertEqual(bytes(out), b"")

    def test_wedged_adapter_says_nothing_at_all(self):
        adapter, out = adapter_with_sink()
        adapter.wedge()
        feed(adapter, frame_bytes([0xAA]))
        adapter.inject(0x123, [1])
        self.assertEqual(bytes(out), b"")

    def test_first_commands_can_be_ignored(self):
        adapter, out = adapter_with_sink(ignore_first=1)
        feed(adapter, frame_bytes([0xAA]))
        self.assertEqual(bytes(out), b"")
        feed(adapter, frame_bytes([0xAA]))
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))

    def test_fast_init_frame_is_unsupported(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x81, 0x33, 0xF1, 0x81]))
        self.assertEqual(bytes(out), frame_bytes([0x7F, 0x81, 0x12]))

    def test_transmit_is_acknowledged_and_recorded(self):
        adapter, out = adapter_with_sink()
        frame = bytes([0x90]) + bytes([0xE0, 0x07, 0, 0]) + bytes([2, 0x3E, 0x00])
        feed(adapter, frame_bytes(list(frame)))
        self.assertEqual(adapter.sent, [(0x7E0, bytes([0x3E, 0x00]))])
        self.assertEqual(bytes(out), frame_bytes([0xD0, 0xE0, 0x00]))

    def test_dropped_acks_send_no_reply_to_a_transmit(self):
        adapter, out = adapter_with_sink()
        adapter.drop_acks = True
        feed(adapter, frame_bytes([0x90] + [0xE0, 0x07, 0, 0, 1, 0x3E]))
        self.assertEqual(len(adapter.sent), 1)
        self.assertEqual(bytes(out), b"")


class DocumentedRepliesTests(unittest.TestCase):
    # Each row is a command payload and the reply payload the protocol doc gives for it (docs/opcom-protocol.md, the
    # command table). Rows the doc marks as hardware-only are included, because the simulator must answer them too.
    REPLIES = [
        ("74", "B4 75 00"),
        ("73 01 00", "B3 01 00"),
        ("73 02 30", "B3 02 00"),
        ("73 03", "B3 03 00"),
        ("AC 01", "EC 01 00"),
        ("8E 01", "CE 01 00"),
        ("8E 02", "CE 02 00"),
        ("84 02", "C4 02 00"),
        ("84 03", "C4 03 00"),
        ("AA", "EA 01 70"),
        ("AB", "EB 4F 49 31 32 33 34 35 36 2D 31 32 33 34"),
        ("3E", "7E 3F 00"),
        ("20 03", "60 03 00"),
        ("20 07", "60 07 00"),
        ("20 08", "60 08 00"),
        ("20 12", "60 12 00"),
        ("20 21", "60 21 00"),
        ("20 22", "60 22 00"),
        ("20 23", "60 23 00"),
        ("20 24", "60 24 00"),
        ("81 02", "C1 02 00"),
        ("81 06", "C1 06 00"),
        ("81 08 04 3C 03 03 03", "C1 08 00"),
        ("81 0A", "C1 0A 00"),
        ("81 0B", "7F 81 12"),
        ("82 01", "C2 01 00"),
        ("82 02", "C2 02 00"),
        ("82 03", "C2 03 00"),
        ("83 03 E8 07 00 00", "C3 03 00"),
        ("77", "7F 77 12"),
    ]

    def test_every_documented_reply_is_given(self):
        for command, reply in self.REPLIES:
            with self.subTest(command=command):
                adapter, out = adapter_with_sink()
                feed(adapter, frame_bytes(bytes.fromhex(command)))
                self.assertEqual(bytes(out), frame_bytes(bytes.fromhex(reply)))


class BurstTests(unittest.TestCase):
    def test_burst_rejection_is_off_by_default(self):
        # Over TCP the simulator cannot tell a burst from merged bytes, so the driver's paced writes must not be rejected.
        adapter, out = adapter_with_sink()
        adapter.receive(frame_bytes([0xAA]))
        self.assertEqual(adapter.bursts, 0)
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))

    def test_a_whole_frame_in_one_write_is_a_burst(self):
        adapter, out = adapter_with_sink(reject_bursts=True)
        adapter.receive(frame_bytes([0xAA]))
        self.assertEqual(adapter.bursts, 1)
        self.assertEqual(adapter.commands, [])  # the command is dropped, not executed
        self.assertEqual(bytes(out), frame_bytes([0x7F, 0x7F, 0x00]))

    def test_a_burst_drops_the_partial_frame_before_it(self):
        adapter, out = adapter_with_sink(reject_bursts=True)
        feed(adapter, frame_bytes([0xAA])[:2])
        adapter.receive(frame_bytes([0xAA])[2:])  # the rest arrives in one write
        self.assertEqual(adapter.bursts, 1)
        self.assertEqual(adapter.commands, [])

    def test_one_byte_writes_are_not_bursts_when_the_rule_is_on(self):
        adapter, out = adapter_with_sink(reject_bursts=True)
        feed(adapter, frame_bytes([0xAA]))
        self.assertEqual(adapter.bursts, 0)
        self.assertEqual(bytes(out), frame_bytes([0xEA, 0x01, 0x70]))


class FilterTests(unittest.TestCase):
    def test_power_on_state_passes_every_id(self):
        adapter, out = adapter_with_sink()
        adapter.inject(0x123, [1])
        self.assertEqual(bytes(out), receive_frame(0x123, [1]))
        self.assertEqual(adapter.filtered, 0)

    def test_slot_write_is_acknowledged(self):
        adapter, out = adapter_with_sink()
        set_slot(adapter, 3, 0x7E8)
        self.assertEqual(bytes(out), frame_bytes([0xC3, 0x03, 0x00]))

    def test_hs_filter_passes_the_response_ids_and_drops_the_rest(self):
        adapter, out = adapter_with_sink()
        program_hs_filter(adapter)
        before = len(out)
        adapter.inject(0x7E8, [0x02, 0x7E, 0x00])
        self.assertEqual(bytes(out[before:]), receive_frame(0x7E8, [0x02, 0x7E, 0x00]))
        adapter.inject(0x7DF, [0x02, 0x01, 0x00])  # the functional request ID is not in the filter
        self.assertEqual(adapter.filtered, 1)
        self.assertEqual(len(out) - before, len(receive_frame(0x7E8, [0x02, 0x7E, 0x00])))

    def test_configuration_mode_receives_nothing(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x82, 0x02]))
        before = len(out)
        adapter.inject(0x7E8, [1])
        self.assertEqual(len(out), before)
        self.assertEqual(adapter.filtered, 1)

    def test_loopback_mode_receives_nothing_from_the_bus(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x82, 0x03]))
        before = len(out)
        adapter.inject(0x7E8, [1])
        self.assertEqual(len(out), before)

    def test_mask_in_slot_2_applies_to_filters_5_to_8(self):
        # Slot 2 is RXM1, which covers RXF2 to RXF5 (slots 5 to 8). A mask of 7F0 lets 20F through
        # filter 200; with the mask at 7FF it would not.
        adapter, out = adapter_with_sink()
        set_slot(adapter, 1, 0x7FF)
        set_slot(adapter, 2, 0x7F0)
        set_slot(adapter, 3, 0x100)
        set_slot(adapter, 5, 0x200)
        feed(adapter, frame_bytes([0x82, 0x01]))
        adapter.inject(0x20F, [1])
        self.assertEqual(bytes(out[-len(receive_frame(0x20F, [1])):]), receive_frame(0x20F, [1]))
        adapter.inject(0x30F, [1])  # not in buffer 0 (7FF to 100) or buffer 1 (7F0 to 200)
        self.assertEqual(adapter.filtered, 1)


class EcuTests(unittest.TestCase):
    def test_tester_present_gets_a_single_frame_reply(self):
        adapter, out = adapter_with_sink()
        EcuStub(adapter)
        # 90 to ID 7E0, DLC 3: the ISO 15765 single frame 02 3E 00 (length 2, then tester present).
        feed(adapter, frame_bytes([0x90, 0xE0, 0x07, 0, 0, 3, 0x02, 0x3E, 0x00]))
        # The reply is a 91 receive frame, big-endian ID 7E8, DLC 3: single frame 02 7E 00.
        self.assertIn(frame_bytes([0x91, 0x00, 0x00, 0x07, 0xE8, 3, 0x02, 0x7E, 0x00]), bytes(out))

    def test_long_response_starts_with_a_first_frame(self):
        adapter, out = adapter_with_sink()
        EcuStub(adapter)
        # 22 F1 90 as a single frame on 7E0, padded to 8 bytes.
        feed(adapter, frame_bytes([0x90, 0xE0, 0x07, 0, 0, 8, 0x03, 0x22, 0xF1, 0x90, 0, 0, 0, 0]))
        # 20 bytes of response: first frame 10 14 then 62 F1 90 ..., and the rest follows as consecutive frames.
        self.assertIn(bytes([0x10, 20, 0x62, 0xF1, 0x90]), bytes(out))


class RecordingPeer:
    """Stands in for the adapter: EcuStub only needs handlers and inject(). It records what the ECU sends."""

    def __init__(self):
        self.handlers = []
        self.injected = []
        self.broadcasts = []

    def inject(self, can_id, data):
        self.injected.append((can_id, bytes(data)))

    def transmit(self, can_id, data):
        for handler in list(self.handlers):
            handler(self, can_id, bytes(data))


class EcuServicesTests(unittest.TestCase):
    # Requests are frames the tester transmits: 7DF for OBD-II (functional), 7E0 for UDS and physical OBD-II. Replies
    # come from 7E8. The values checked are the simulator's own sample values, not a vehicle's.

    def test_mode_01_supported_pids_bitmap(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x01, 0x00])
        # Bits 28, 27, 21, 20, 19, 17 and 15 are PIDs 04, 05, 0B, 0C, 0D, 0F and 11; bit 0 says the next range (0x20 on) has entries.
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x06, 0x41, 0x00, 0x18, 0x3A, 0x80, 0x01]))])

    def test_mode_01_known_pid(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x01, 0x0C])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x04, 0x41, 0x0C, 0x1A, 0xF8]))])

    def test_mode_01_unknown_pid_gets_no_reply_on_either_address(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x01, 0xFE])
        peer.transmit(0x7E0, [0x02, 0x01, 0xFE])
        self.assertEqual(peer.injected, [])

    def test_mode_03_lists_confirmed_codes_and_mode_07_pending(self):
        peer = RecordingPeer()
        EcuStub(peer, dtcs=[(0x0301, 0x08), (0x0420, 0x04)])
        peer.transmit(0x7DF, [0x01, 0x03])
        peer.transmit(0x7DF, [0x01, 0x07])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x04, 0x43, 0x01, 0x03, 0x01])),
                                         (0x7E8, bytes([0x04, 0x47, 0x01, 0x04, 0x20]))])

    def test_mode_04_clears_stored_codes(self):
        peer = RecordingPeer()
        EcuStub(peer, dtcs=[(0x0301, 0x08)], permanent=[0x0171])
        peer.transmit(0x7DF, [0x01, 0x04])
        peer.transmit(0x7DF, [0x01, 0x03])
        peer.transmit(0x7DF, [0x01, 0x0A])
        # Mode 04 clears the stored codes; a permanent code stays (mode 0A still lists it).
        self.assertEqual(peer.injected, [(0x7E8, b"\x01\x44"), (0x7E8, bytes([0x02, 0x43, 0x00])),
                                         (0x7E8, bytes([0x04, 0x4A, 0x01, 0x01, 0x71]))])

    def test_mode_06_supported_tids_bitmap_is_empty(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x06, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x06, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00]))])

    def test_mode_09_supported_ids_bitmap(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x09, 0x00])
        # IDs 02, 04, 06 and 0A: bits 30, 28, 26 and 22.
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x06, 0x49, 0x00, 0x54, 0x40, 0x00, 0x00]))])

    def test_mode_09_vin_is_a_multi_frame_answer_and_follows_flow_control(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x02, 0x09, 0x02])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x10, 0x14, 0x49, 0x02, 0x01, 0x53, 0x49, 0x4D]))])
        # The tester's flow control goes to 7E0 (physical). The ECU then sends the rest as consecutive frames 21 and 22.
        peer.transmit(0x7E0, [0x30, 0x00, 0x00])
        self.assertEqual(peer.injected[1:], [(0x7E8, bytes([0x21]) + b"ULATEDV"),
                                             (0x7E8, bytes([0x22]) + b"IN00001")])

    def test_mode_0a_lists_permanent_codes(self):
        peer = RecordingPeer()
        EcuStub(peer, permanent=[0x0171])
        peer.transmit(0x7DF, [0x01, 0x0A])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x04, 0x4A, 0x01, 0x01, 0x71]))])

    def test_uds_tester_present_and_session_control(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7E0, [0x02, 0x3E, 0x00])
        peer.transmit(0x7E0, [0x02, 0x10, 0x01])
        peer.transmit(0x7E0, [0x02, 0x10, 0x05])
        peer.transmit(0x7E0, [0x02, 0x3E, 0x80])  # suppressed: no reply
        self.assertEqual(peer.injected, [
            (0x7E8, b"\x02\x7E\x00"),
            (0x7E8, bytes([0x06, 0x50, 0x01, 0x00, 0x32, 0x01, 0xF4])),
            (0x7E8, bytes([0x03, 0x7F, 0x10, 0x12])),
        ])

    def test_uds_read_data_by_identifier_multi_frame(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7E0, [0x03, 0x22, 0xF1, 0x91])
        # 62 F1 91 then SIMHW01: ten bytes, so the first frame carries the length 0x0A.
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x10, 0x0A, 0x62, 0xF1, 0x91, 0x53, 0x49, 0x4D]))])

    def test_uds_unknown_identifier_is_negative_on_physical_and_silent_on_functional(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7E0, [0x03, 0x22, 0xF1, 0xA0])
        peer.transmit(0x7DF, [0x03, 0x22, 0xF1, 0xA0])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x03, 0x7F, 0x22, 0x31]))])

    def test_unsupported_uds_service_gets_service_not_supported_on_physical_only(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7E0, [0x02, 0x29, 0x00])  # authentication: not modelled
        peer.transmit(0x7DF, [0x02, 0x29, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x03, 0x7F, 0x29, 0x11]))])

    def test_write_data_by_identifier_is_stored_and_acknowledged(self):
        peer = RecordingPeer()
        ecu = EcuStub(peer)
        peer.transmit(0x7E0, [0x04, 0x2E, 0xF1, 0x90, 0xAA])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x03, 0x6E, 0xF1, 0x90]))])
        self.assertEqual(ecu.received, [bytes([0x2E, 0xF1, 0x90, 0xAA])])

    def test_uds_14_clears_stored_codes(self):
        peer = RecordingPeer()
        EcuStub(peer, dtcs=[(0x0301, 0x08)])
        peer.transmit(0x7E0, [0x04, 0x14, 0xFF, 0xFF, 0xFF])
        peer.transmit(0x7DF, [0x01, 0x03])
        self.assertEqual(peer.injected, [(0x7E8, b"\x01\x54"), (0x7E8, bytes([0x02, 0x43, 0x00]))])

    def test_uds_19_02_reports_codes_whose_status_matches_the_mask(self):
        peer = RecordingPeer()
        EcuStub(peer, dtcs=[(0x0301, 0x08), (0x0420, 0x04)])
        peer.transmit(0x7E0, [0x03, 0x19, 0x02, 0x04])
        # Availability mask FF, then the 0420 record: code, failure type 00, status 04.
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x07, 0x59, 0x02, 0xFF, 0x04, 0x20, 0x00, 0x04]))])


class FreezeFrameTests(unittest.TestCase):
    # Caruspex asks for the freeze frame with mode 02: PID 02 gives the code that stored it, the other PIDs give
    # its values, and PID 00 the supported ones. Frame 0 is the only one the engine stores.

    def test_pid_02_gives_the_trigger_code_of_frame_0(self):
        peer = RecordingPeer()
        EcuStub(peer, freeze=(0x0301, OBD_PIDS))
        peer.transmit(0x7DF, [0x03, 0x02, 0x02, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x05, 0x42, 0x02, 0x00, 0x03, 0x01]))])

    def test_a_later_frame_is_empty(self):
        peer = RecordingPeer()
        EcuStub(peer, freeze=(0x0301, OBD_PIDS))
        peer.transmit(0x7DF, [0x03, 0x02, 0x02, 0x01])
        self.assertEqual(peer.injected, [])

    def test_a_stored_pid_gives_its_value_in_the_frame(self):
        peer = RecordingPeer()
        EcuStub(peer, freeze=(0x0301, OBD_PIDS))
        peer.transmit(0x7DF, [0x03, 0x02, 0x0C, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x05, 0x42, 0x0C, 0x00, 0x1A, 0xF8]))])

    def test_pid_00_gives_the_supported_pids_of_the_frame(self):
        peer = RecordingPeer()
        EcuStub(peer, freeze=(0x0301, OBD_PIDS))
        peer.transmit(0x7DF, [0x03, 0x02, 0x00, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x07, 0x42, 0x00, 0x00, 0x18, 0x3A, 0x80, 0x01]))])

    def test_an_unstored_pid_gets_no_reply(self):
        peer = RecordingPeer()
        EcuStub(peer, freeze=(0x0301, OBD_PIDS))
        peer.transmit(0x7DF, [0x03, 0x02, 0x10, 0x00])
        self.assertEqual(peer.injected, [])

    def test_no_freeze_frame_gets_no_reply(self):
        peer = RecordingPeer()
        EcuStub(peer)
        peer.transmit(0x7DF, [0x03, 0x02, 0x02, 0x00])
        self.assertEqual(peer.injected, [])

    def test_the_fleet_engine_stores_p0301_and_one_freeze_frame(self):
        peer = RecordingPeer()
        build_fleet(peer)
        peer.transmit(0x7DF, [0x01, 0x03])
        peer.transmit(0x7DF, [0x03, 0x02, 0x02, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x04, 0x43, 0x01, 0x03, 0x01])),
                                         (0x7E8, bytes([0x05, 0x42, 0x02, 0x00, 0x03, 0x01]))])


def uds_request(peer, payload, can_id=0x7E0):
    """Send one UDS request from the tester as ISO 15765-2 frames (single or first frame and consecutive frames)."""
    if len(payload) <= 7:
        peer.transmit(can_id, [len(payload)] + list(payload))
        return
    peer.transmit(can_id, [0x10 | (len(payload) >> 8), len(payload) & 0xFF] + list(payload[:6]))
    for index, start in enumerate(range(6, len(payload), 7), start=1):
        peer.transmit(can_id, [0x20 | (index & 0x0F)] + list(payload[start:start + 7]))


def last_reply(peer):
    """The UDS payload of the last single-frame reply the ECU sent. A flow control frame from the ECU comes before it,
    so this takes the last frame; the length byte is left out."""
    return peer.injected[-1][1][1:]


def unlock(peer):
    """Security access, seed 1234 and key XOR A5 (the simulator's sample values)."""
    uds_request(peer, [0x27, 0x01])
    uds_request(peer, [0x27, 0x02] + [b ^ 0xA5 for b in SECURITY_SEED])


def unlocked_ecu(peer):
    """An ECU in the programming session with security access granted."""
    ecu = EcuStub(peer)
    uds_request(peer, [0x10, 0x02])
    unlock(peer)
    return ecu


class UdsProgrammingTests(unittest.TestCase):
    def test_security_access_grants_on_the_right_key(self):
        peer = RecordingPeer()
        ecu = EcuStub(peer)
        uds_request(peer, [0x27, 0x01])
        self.assertEqual(last_reply(peer), bytes([0x67, 0x01, 0x12, 0x34]))
        uds_request(peer, [0x27, 0x02, 0xB7, 0x91])  # 12 XOR A5 = B7, 34 XOR A5 = 91
        self.assertEqual(last_reply(peer), bytes([0x67, 0x02]))
        self.assertTrue(ecu.unlocked)

    def test_wrong_keys_are_refused_and_the_third_is_exceeded(self):
        peer = RecordingPeer()
        ecu = EcuStub(peer)
        for expected in (0x35, 0x35, 0x36):
            uds_request(peer, [0x27, 0x01])
            uds_request(peer, [0x27, 0x02, 0x00, 0x00])
            self.assertEqual(last_reply(peer), bytes([0x7F, 0x27, expected]))
        self.assertFalse(ecu.unlocked)

    def test_a_key_without_a_seed_is_a_sequence_error(self):
        peer = RecordingPeer()
        EcuStub(peer)
        uds_request(peer, [0x27, 0x02, 0xB7, 0x91])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x27, 0x24]))

    def test_download_needs_the_programming_session_and_security(self):
        peer = RecordingPeer()
        EcuStub(peer)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x34, 0x7F]))  # not in the programming session
        uds_request(peer, [0x10, 0x02])
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x34, 0x33]))  # session right, security locked

    def test_download_blocks_and_exit_store_the_image_and_read_it_back(self):
        peer = RecordingPeer()
        ecu = unlocked_ecu(peer)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x74, 0x20, 0x00, 0x20]))
        uds_request(peer, [0x36, 0x01, 1, 2, 3])
        self.assertEqual(last_reply(peer), bytes([0x76, 0x01]))
        uds_request(peer, [0x36, 0x02, 4, 5])
        self.assertEqual(last_reply(peer), bytes([0x76, 0x02]))
        uds_request(peer, [0x37])
        self.assertEqual(last_reply(peer), bytes([0x77]))
        self.assertEqual(ecu.memory, {0x00100000: bytes([1, 2, 3, 4, 5])})
        uds_request(peer, [0x23, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x63, 1, 2, 3, 4, 5]))

    def test_block_counter_out_of_order_is_refused(self):
        peer = RecordingPeer()
        unlocked_ecu(peer)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        uds_request(peer, [0x36, 0x02, 1])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x36, 0x73]))

    def test_transfer_without_a_download_is_a_sequence_error(self):
        peer = RecordingPeer()
        unlocked_ecu(peer)
        uds_request(peer, [0x36, 0x01, 1])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x36, 0x24]))

    def test_exit_before_every_byte_is_refused_and_overrun_is_out_of_range(self):
        peer = RecordingPeer()
        unlocked_ecu(peer)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        uds_request(peer, [0x36, 0x01, 1, 2])
        uds_request(peer, [0x37])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x37, 0x24]))
        uds_request(peer, [0x36, 0x02, 3, 4, 5, 6])  # two bytes still to come, four sent
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x36, 0x31]))

    def test_block_counter_wraps_after_ff(self):
        peer = RecordingPeer()
        ecu = unlocked_ecu(peer)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00])  # 256 bytes
        for sequence in list(range(0x01, 0x100)) + [0x00]:
            uds_request(peer, [0x36, sequence] + [sequence & 0xFF])
        self.assertEqual(last_reply(peer), bytes([0x76, 0x00]))
        self.assertEqual(len(ecu.download["data"]), 256)

    def test_erase_needs_security_and_clears_memory(self):
        peer = RecordingPeer()
        ecu = unlocked_ecu(peer)
        ecu.memory = {0x00100000: bytes([9])}
        uds_request(peer, [0x31, 0x01, 0xFF, 0x00])
        self.assertEqual(last_reply(peer), bytes([0x71, 0x01, 0xFF, 0x00, 0x00]))
        self.assertEqual(ecu.memory, {})

    def test_erase_refused_when_locked(self):
        peer = RecordingPeer()
        EcuStub(peer)
        uds_request(peer, [0x10, 0x02])
        uds_request(peer, [0x31, 0x01, 0xFF, 0x00])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x31, 0x33]))

    def test_dependency_check_needs_only_the_programming_session(self):
        peer = RecordingPeer()
        EcuStub(peer)
        uds_request(peer, [0x31, 0x01, 0x02, 0x03])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x31, 0x7F]))
        uds_request(peer, [0x10, 0x02])
        uds_request(peer, [0x31, 0x01, 0x02, 0x03])
        self.assertEqual(last_reply(peer), bytes([0x71, 0x01, 0x02, 0x03, 0x00]))
        uds_request(peer, [0x31, 0x01, 0x12, 0x34])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x31, 0x31]))

    def test_write_memory_needs_security_and_is_read_back(self):
        peer = RecordingPeer()
        ecu = EcuStub(peer)
        request = [0x3D, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xDE, 0xAD, 0xBE, 0xEF]
        uds_request(peer, request)
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x3D, 0x7F]))
        uds_request(peer, [0x10, 0x02])
        uds_request(peer, request)
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x3D, 0x33]))
        unlock(peer)
        uds_request(peer, request)
        self.assertEqual(last_reply(peer), bytes([0x7D]))
        self.assertEqual(ecu.memory, {0x00100000: bytes([0xDE, 0xAD, 0xBE, 0xEF])})

    def test_reset_returns_the_ecu_to_the_start_state(self):
        peer = RecordingPeer()
        ecu = unlocked_ecu(peer)
        uds_request(peer, [0x11, 0x01])
        self.assertEqual(last_reply(peer), bytes([0x51, 0x01]))
        self.assertFalse(ecu.unlocked)
        self.assertEqual(ecu.session, 0x01)
        uds_request(peer, [0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x34, 0x7F]))

    def test_read_outside_a_written_region_is_out_of_range(self):
        peer = RecordingPeer()
        EcuStub(peer)
        uds_request(peer, [0x23, 0x44, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05])
        self.assertEqual(last_reply(peer), bytes([0x7F, 0x23, 0x31]))

    def test_communication_control_and_dtc_setting_are_acknowledged(self):
        peer = RecordingPeer()
        ecu = EcuStub(peer)
        uds_request(peer, [0x28, 0x03])
        uds_request(peer, [0x85, 0x02])
        uds_request(peer, [0x28, 0x04])
        uds_request(peer, [0x85, 0x05])
        uds_request(peer, [0x28, 0x83])  # suppressed: no reply
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x02, 0x68, 0x03])), (0x7E8, bytes([0x02, 0xC5, 0x02])),
                                         (0x7E8, bytes([0x03, 0x7F, 0x28, 0x12])),
                                         (0x7E8, bytes([0x03, 0x7F, 0x85, 0x12]))])
        self.assertEqual((ecu.comm_control, ecu.dtc_setting), (0x03, 0x02))

    def test_services_the_model_does_not_cover_are_not_supported_and_silent_on_functional(self):
        peer = RecordingPeer()
        EcuStub(peer)
        unmodelled = (0x24, 0x29, 0x2A, 0x2C, 0x2F, 0x35, 0x38, 0x83, 0x84, 0x86, 0x87)
        for sid in unmodelled:
            uds_request(peer, [sid, 0x00])
            peer.transmit(0x7DF, [0x02, sid, 0x00])
        self.assertEqual(peer.injected, [(0x7E8, bytes([0x03, 0x7F, sid, 0x11])) for sid in unmodelled])


class BusSelectTests(unittest.TestCase):
    def test_the_last_channel_select_sets_the_bus(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x20, 0x22]))
        self.assertEqual(adapter.bus, "hs")
        feed(adapter, frame_bytes([0x20, 0x24]))  # MS-CAN: 20 22 then 20 24, as the driver's setup sends it
        self.assertEqual(adapter.bus, "ms")
        feed(adapter, frame_bytes([0x20, 0x21]))  # single-wire CAN: 20 21 alone
        self.assertEqual(adapter.bus, "ls")
        feed(adapter, frame_bytes([0x20, 0x22]))
        feed(adapter, frame_bytes([0x20, 0x23]))  # HS-CAN again
        self.assertEqual(adapter.bus, "hs")


class BusTrafficTests(unittest.TestCase):
    def selected(self, bus_select):
        adapter, out = adapter_with_sink(bus_traffic=True)
        feed(adapter, frame_bytes(bus_select))
        sent = []
        real_inject = adapter.inject

        def record(can_id, data):
            sent.append(can_id)
            real_inject(can_id, data)

        adapter.inject = record  # the traffic calls inject, so this sees every frame before the receive filter
        return adapter, out, sent

    def test_ms_sends_63_frames_a_second_over_its_30_ids(self):
        adapter, out, sent = self.selected([0x20, 0x24])
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        self.assertEqual(len(sent), 63)
        self.assertEqual(set(sent), set(range(0x200, 0x21E)))

    def test_single_wire_sends_65_frames_a_second_over_its_31_ids(self):
        adapter, out, sent = self.selected([0x20, 0x21])
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        self.assertEqual(len(sent), 65)
        self.assertEqual(set(sent), set(range(0x300, 0x31F)))

    def test_hs_has_no_sample_traffic(self):
        adapter, out, sent = self.selected([0x20, 0x23])
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(5.0)
        self.assertEqual(sent, [])

    def test_no_traffic_unless_the_option_is_on(self):
        adapter, out = adapter_with_sink()
        feed(adapter, frame_bytes([0x20, 0x24]))
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        self.assertEqual(adapter.filtered, 0)
        self.assertIsNone(adapter.traffic)

    def test_time_in_another_mode_is_skipped_not_sent_later(self):
        adapter, out, sent = self.selected([0x20, 0x24])
        adapter.poll_traffic(0.0)
        feed(adapter, frame_bytes([0x82, 0x02]))  # configuration: the module does not receive
        adapter.poll_traffic(1.0)
        self.assertEqual(sent, [])
        feed(adapter, frame_bytes([0x82, 0x01]))
        adapter.poll_traffic(2.0)
        self.assertEqual(len(sent), 63)  # one second of frames, not the second that was paused

    def test_the_hardware_filter_drops_the_traffic_it_does_not_pass(self):
        adapter, out = adapter_with_sink(bus_traffic=True)
        feed(adapter, frame_bytes([0x20, 0x24]))
        # The filter is written in configuration mode, as the driver does: both masks 7FF, one filter 200.
        feed(adapter, frame_bytes([0x82, 0x02]))
        set_slot(adapter, 1, 0x7FF)
        set_slot(adapter, 2, 0x7FF)
        set_slot(adapter, 3, 0x200)
        feed(adapter, frame_bytes([0x82, 0x01]))
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        # Only ID 200 passes. It is one frame in every 30, so 3 of the 63 pass and 60 are filtered.
        self.assertEqual(adapter.filtered, 60)


class EcuOnBusTests(unittest.TestCase):
    def test_no_module_answers_off_hs_can(self):
        adapter, out = adapter_with_sink()
        EcuStub(adapter)
        request = frame_bytes([0x90, 0xE0, 0x07, 0, 0, 3, 0x02, 0x3E, 0x00])
        feed(adapter, frame_bytes([0x20, 0x24]))  # MS-CAN
        feed(adapter, request)
        self.assertNotIn(receive_frame(0x7E8, [0x02, 0x7E, 0x00]), bytes(out))
        feed(adapter, frame_bytes([0x20, 0x23]))  # HS-CAN: the simulated ECU answers again
        feed(adapter, request)
        self.assertIn(receive_frame(0x7E8, [0x02, 0x7E, 0x00]), bytes(out))


class FleetTests(unittest.TestCase):
    # The fleet is the six control units of FLEET on one bus. Their values are sample values, not a vehicle's.

    def test_the_fleet_has_one_unit_per_request_address(self):
        stubs = build_fleet(RecordingPeer())
        self.assertEqual([ecu.request_id for ecu in stubs], [0x7E0, 0x7E1, 0x760, 0x737, 0x720, 0x744])
        self.assertEqual([ecu.response_id for ecu in stubs], [0x7E8, 0x7E9, 0x768, 0x73F, 0x728, 0x74C])
        self.assertEqual(len({ecu.dids[0xF187] for ecu in stubs}), len(stubs))   # each unit has its own part number

    def test_each_unit_answers_on_its_own_address_only(self):
        peer = RecordingPeer()
        build_fleet(peer)
        for spec in FLEET:
            peer.transmit(spec["request"], [0x02, 0x3E, 0x00])   # tester present, physical
        self.assertEqual(peer.injected, [(spec["request"] + 8, bytes([0x02, 0x7E, 0x00])) for spec in FLEET])

    def test_only_the_engine_answers_obd(self):
        peer = RecordingPeer()
        build_fleet(peer)
        peer.transmit(0x7DF, [0x02, 0x01, 0x0C])
        self.assertEqual([can_id for can_id, _ in peer.injected], [0x7E8])
        peer.injected.clear()
        peer.transmit(0x7E1, [0x02, 0x01, 0x0C])   # a physical OBD-II request to the gearbox gets no reply
        self.assertEqual(peer.injected, [])

    def test_a_functional_tester_present_gets_one_reply_from_each_unit(self):
        peer = RecordingPeer()
        build_fleet(peer)
        peer.transmit(0x7DF, [0x02, 0x3E, 0x00])
        self.assertEqual(sorted(can_id for can_id, _ in peer.injected), sorted(spec["request"] + 8 for spec in FLEET))

    def test_each_unit_reports_its_own_identification(self):
        peer = RecordingPeer()
        build_fleet(peer)
        peer.transmit(0x7E1, [0x03, 0x22, 0xF1, 0x95])   # the gearbox's software number: 13 bytes, so two frames
        peer.transmit(0x7E1, [0x30, 0x00, 0x00])         # the tester's flow control; the unit then sends the rest
        self.assertEqual([can_id for can_id, _ in peer.injected], [0x7E9, 0x7E9])
        first, rest = peer.injected[0][1], peer.injected[1][1]
        self.assertEqual(first[:2], bytes([0x10, 0x0D]))
        self.assertEqual(first[2:8] + rest[1:8], b"\x62\xF1\x95SIMGBXSW01")

    def test_broadcast_rates_add_up_on_hs_can(self):
        adapter, out = adapter_with_sink()
        build_fleet(adapter)
        sent = []
        real_inject = adapter.inject
        adapter.inject = lambda can_id, data: (sent.append(can_id), real_inject(can_id, data))
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        self.assertEqual(len(sent), 105)
        self.assertEqual(sorted(set(sent)), [0x0F0, 0x1A0, 0x1B0, 0x2C0, 0x3D0, 0x4A0])

    def test_no_broadcast_on_medium_speed(self):
        adapter, out = adapter_with_sink()
        build_fleet(adapter)
        adapter.bus = "ms"
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(5.0)
        self.assertEqual(adapter.filtered, 0)
        self.assertEqual(out, bytearray())

    def test_the_default_hardware_filter_drops_the_broadcasts(self):
        adapter, out = adapter_with_sink()
        build_fleet(adapter)
        program_hs_filter(adapter)
        out.clear()
        adapter.poll_traffic(0.0)
        adapter.poll_traffic(1.0)
        self.assertEqual(adapter.filtered, 105)   # every status frame is outside 7E8 to 7ED
        self.assertEqual(out, bytearray())

    def test_no_broadcast_when_the_fleet_is_built_without_it(self):
        peer = RecordingPeer()
        build_fleet(peer, broadcast=False)
        self.assertEqual(peer.broadcasts, [])


class ServerTests(unittest.TestCase):
    def test_server_takes_clients_one_after_another(self):
        server = RunningServer()
        try:
            for _ in range(2):
                with socket.create_connection(("127.0.0.1", server.port), timeout=5) as client:
                    # One byte per write, a few milliseconds apart: the cable's own pattern, so the
                    # simulator does not read the frame as a burst.
                    for byte in frame_bytes([0xAA]):
                        client.sendall(bytes([byte]))
                        time.sleep(0.005)
                    self.assertEqual(read_frame(client), frame_bytes([0xEA, 0x01, 0x70]))
        finally:
            server.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
