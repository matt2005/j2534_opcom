#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""End-to-end tests of the driver libraries against a wire peer (sim/opcom_sim.py).

The libraries are loaded through ctypes and called exactly as a J2534 application would. The
peer is an emulator of the adapter's documented replies, so these tests show the driver follows
docs/opcom-protocol.md. They do not show the adapter, the FTDI cable, bus timing or a vehicle
behave that way.
"""

import argparse
import ctypes
import os
import struct
import sys
import tempfile
import time
import unittest
from ctypes import POINTER, byref, c_char_p, c_int32, c_uint32, c_ubyte, c_void_p

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sim_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'sim')
sys.path.insert(0, sim_dir)
from j2534 import *  # noqa: E402,F401,F403
from opcom_sim import EcuStub, Peer, build_fleet  # noqa: E402

NATIVE = None
LEGACY = None

# What a connect to HS-CAN sends: the bus setup, then the initial filter (both masks 7FF, the OBD-II response IDs 7E8 to 7ED).
HS_SETUP = [bytes.fromhex(x) for x in ("2022", "2023", "8E01", "8102")]
DEFAULT_FILTER = [bytes.fromhex(x) for x in (
    "8202", "83 01 FF 07 00 00".replace(" ", ""), "83 02 FF 07 00 00".replace(" ", ""),
    "83 03 E8 07 00 00".replace(" ", ""), "83 04 E9 07 00 00".replace(" ", ""), "83 05 EA 07 00 00".replace(" ", ""),
    "83 06 EB 07 00 00".replace(" ", ""), "83 07 EC 07 00 00".replace(" ", ""), "83 08 ED 07 00 00".replace(" ", ""),
    "8201")]


class Base(unittest.TestCase):
    version = (1, 0x70)

    def setUp(self):
        self.peers = []
        self.tmp = tempfile.TemporaryDirectory()
        self.device = c_uint32(0)
        self.opened = False

    def tearDown(self):
        if self.opened:
            self.lib.PassThruClose(self.device)
        for peer in self.peers:
            peer.close()
        self.tmp.cleanup()
        os.environ.pop("OPCOM_DRIVER_CONFIG", None)

    def peer(self, **options):
        peer = Peer(**options)
        self.peers.append(peer)
        return peer

    def configure(self, peer, transmit=True, extra=""):
        path = write_driver_config(os.path.join(self.tmp.name, "opcom.ini"), "tcp", peer.port,
                                   checksum="length" if peer.checksum_with_length else "payload",
                                   rx_order="be" if peer.rx_id_big_endian else "le",
                                   allow_transmit=transmit, reply_timeout=300, extra=extra)
        os.environ["OPCOM_DRIVER_CONFIG"] = path

    def enable_trace(self):
        """Switch the driver's trace on, with the log directory under the test's temp folder (POSIX only)."""
        if sys.platform in ("win32", "darwin"):
            self.skipTest("the log directory is set through XDG_STATE_HOME")
        self.state = os.path.join(self.tmp.name, "state")
        os.environ["XDG_STATE_HOME"] = self.state
        self.addCleanup(os.environ.pop, "XDG_STATE_HOME", None)
        with open(os.environ["OPCOM_DRIVER_CONFIG"], "a") as handle:
            handle.write("[logging]\nEnabled=1\n")

    def trace_text(self):
        folder = os.path.join(self.state, "opcom")
        names = [n for n in os.listdir(folder) if n.endswith(".log") and not n.endswith(".frames.log")]
        return "".join(open(os.path.join(folder, n)).read() for n in names)

    def last_error(self):
        text = ctypes.create_string_buffer(80)
        self.lib.PassThruGetLastError(text)
        return text.value.decode()


class NativeCase(Base):
    lib = None

    @classmethod
    def setUpClass(cls):
        if not NATIVE:
            raise unittest.SkipTest("no --native library")
        cls.lib = load(NATIVE)

    def open(self, **peer_options):
        peer = self.peer(**peer_options)
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        return peer

    def connect(self, pins=(6, 14), protocol=CAN, flags=0, baud=500000):
        channel = c_uint32(0)
        array = (c_uint32 * len(pins))(*pins)
        resources = Resource(1, len(pins), array)
        status = self.lib.PassThruConnect(self.device, protocol, flags, baud, resources, byref(channel))
        return status, channel

    def open_can(self, transmit=True, extra="", **peer_options):
        peer = self.peer(**peer_options)
        self.configure(peer, transmit, extra)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        return peer, channel

    def pass_all(self, channel):
        mask, keep1 = message(CAN, [0, 0, 0, 0])
        pattern, keep2 = message(CAN, [0, 0, 0, 0])
        filter_id = c_uint32(0)
        self.assertEqual(self.lib.PassThruStartMsgFilter(channel, PASS_FILTER, byref(mask), byref(pattern),
                                                         byref(filter_id)), OK)
        return filter_id

    def read(self, channel, count=1, timeout=0):
        return read_messages(self.lib, channel, count, timeout)

    def read_until(self, channel, predicate, timeout=3.0):
        return read_until(self.lib, channel, predicate, timeout)

    def queue(self, channel, protocol, data, flags=0, handle=0):
        return queue_messages(self.lib, channel, protocol, data, flags, handle)


class OpenCloseTests(NativeCase):
    def test_open_runs_init_and_reports_version(self):
        peer = self.open()
        self.assertEqual(peer.commands, [bytes.fromhex(x) for x in (
            "AB", "AA", "AC01", "74", "73 01 00 F6", "73 02 30 EC", "73 03", "8E02", "84 02".replace(" ", ""))])
        firmware, dll, api = (ctypes.create_string_buffer(80) for _ in range(3))
        self.assertEqual(self.lib.PassThruReadVersion(self.device, firmware, dll, api), OK)
        self.assertEqual(firmware.value, b"OP-COM 1.70")
        self.assertEqual(api.value, b"05.00")

    def test_frames_log_holds_the_replies_as_well_as_the_commands(self):
        if sys.platform in ("win32", "darwin"):
            self.skipTest("the log directory is set through XDG_STATE_HOME")
        state = os.path.join(self.tmp.name, "state")
        os.environ["XDG_STATE_HOME"] = state
        self.addCleanup(os.environ.pop, "XDG_STATE_HOME", None)
        peer = self.peer()
        self.configure(peer)
        with open(os.environ["OPCOM_DRIVER_CONFIG"], "a") as handle:
            handle.write("[logging]\nEnabled=1\n")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        logs = [name for name in os.listdir(os.path.join(state, "opcom")) if name.endswith(".frames.log")]
        self.assertEqual(len(logs), 1)
        with open(os.path.join(state, "opcom", logs[0])) as handle:
            lines = handle.read().splitlines()
        sent = [line.split("hex=")[1] for line in lines if " dir=TX " in line]
        received = [line.split("hex=")[1] for line in lines if " dir=RX " in line]
        self.assertEqual(len(sent), 9)
        # One reply per init command, as the payload: the code is 0x40 + the command, except AA and AB.
        self.assertEqual([hex[:2] for hex in received],
                         ["eb", "ea", "ec", "b4", "b3", "b3", "b3", "ce", "c4"])

    def test_bus_frames_are_logged_only_when_asked_for(self):
        if sys.platform in ("win32", "darwin"):
            self.skipTest("the log directory is set through XDG_STATE_HOME")
        for index, setting in enumerate(("0", "1")):
            state = os.path.join(self.tmp.name, "state%d" % index)
            os.environ["XDG_STATE_HOME"] = state
            self.addCleanup(os.environ.pop, "XDG_STATE_HOME", None)
            peer = self.peer()
            # The hardware filter is 7E8 to 7ED on HS-CAN; HwFilterIds=all lets the 0x201 frame through.
            self.configure(peer, extra="HwFilterIds=all")
            with open(os.environ["OPCOM_DRIVER_CONFIG"], "a") as handle:
                handle.write("[logging]\nEnabled=1\nBusFrames=%s\n" % setting)
            self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
            self.opened = True
            status, channel = self.connect()
            self.assertEqual(status, OK, self.last_error())
            self.pass_all(channel)
            peer.inject(0x201, [5, 6])
            self.assertEqual(self.read(channel, 1, 1000)[0], OK)
            self.assertEqual(self.lib.PassThruClose(self.device), OK)
            self.opened = False
            logs = [name for name in os.listdir(os.path.join(state, "opcom")) if name.endswith(".frames.log")]
            with open(os.path.join(state, "opcom", logs[0])) as handle:
                received = [line.split("hex=")[1] for line in handle.read().splitlines() if " dir=RX " in line]
            frames = [hex for hex in received if hex.startswith("91")]
            # 91 <ID 4 bytes> <dlc> <data>: 0x201 big endian, two data bytes.
            self.assertEqual(frames, ["9100000201020506"] if setting == "1" else [], setting)
            self.tearDown()
            self.setUp()

    def test_first_command_lost_after_a_power_up_is_asked_again(self):
        peer = self.peer(ignore_first=1)
        self.configure(peer)
        started = time.time()
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        self.assertEqual(peer.commands[:2], [bytes.fromhex("AB"), bytes.fromhex("AB")])
        self.assertGreater(time.time() - started, 0.3)

    def test_two_lost_first_commands_fail_the_open_with_replug_advice(self):
        peer = self.peer(ignore_first=2)
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), ERR_DEVICE_NOT_CONNECTED)
        self.assertIn("unplug USB and car", self.last_error())
        self.assertLessEqual(len(self.last_error()), 79)

    def inject_burst(self, peer, count, spacing=0.008):
        for i in range(count):
            peer.inject(0x7E8, [i & 0xFF])
            time.sleep(spacing)

    def test_adapter_that_locks_up_while_receiving_is_reported_with_the_recovery(self):
        peer = self.peer()
        self.configure(peer)
        self.enable_trace()
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        self.pass_all(channel)
        self.inject_burst(peer, 80)           # about 100 frames per second for most of a second
        status, got = self.read(channel, 100, 500)
        self.assertGreaterEqual(len(got), 50)
        peer.wedge()
        # The watchdog sees fast frames stop, asks the adapter and gets no answer: the next read says why.
        status, got = self.read(channel, 1, 8000)
        self.assertEqual(status, ERR_DEVICE_NOT_CONNECTED)
        self.assertIn("unplug it from USB and the car", self.last_error())
        self.assertLessEqual(len(self.last_error()), 79)
        text = self.trace_text()
        self.assertIn("Recovery: unplug the cable from USB and from the vehicle", text)
        # The recovery: close, and after the replug a new open works.
        self.assertEqual(self.lib.PassThruClose(self.device), OK)
        self.opened = False
        self.tearDown()
        self.setUp()
        self.open()

    def test_quiet_bus_after_fast_frames_is_not_a_lock_up(self):
        peer = self.peer()
        self.configure(peer)
        self.enable_trace()
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        self.pass_all(channel)
        self.inject_burst(peer, 80)
        self.read(channel, 100, 500)
        # Ignition off: frames stop, the adapter still answers.
        status, got = self.read(channel, 1, 4000)
        self.assertNotEqual(status, ERR_DEVICE_NOT_CONNECTED)
        self.assertIn("the adapter answers: the bus is quiet", self.trace_text())
        self.assertEqual(self.read(channel, 1, 0)[0], ERR_BUFFER_EMPTY)

    def test_receive_rate_above_the_adapter_limit_is_traced(self):
        peer = self.peer()
        self.configure(peer)
        self.enable_trace()
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        self.pass_all(channel)
        for i in range(300):
            peer.inject(0x7E8, [i & 0xFF])
        self.read(channel, 300, 2000)
        self.assertEqual(self.lib.PassThruClose(self.device), OK)
        self.opened = False
        text = self.trace_text()
        self.assertIn("receive rate:", text)
        self.assertIn("about 300 per second", text)
        self.assertRegex(text, r"rate warnings")

    def test_open_fails_when_the_adapter_is_silent(self):
        peer = self.peer(silent=True)
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), ERR_DEVICE_NOT_CONNECTED)
        self.assertIn("no reply", self.last_error())

    def test_open_refuses_old_firmware(self):
        peer = self.peer(version=(1, 0x45))
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), ERR_OPEN_FAILED)
        self.assertIn("FirmwareMin", self.last_error())

    def test_payload_only_checksum_mode(self):
        peer = self.peer(checksum_with_length=False)
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True

    def test_wrong_name_and_second_open(self):
        peer = self.peer()
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:Other", byref(self.device)), ERR_OPEN_FAILED)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK)
        self.opened = True
        again = c_uint32(0)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(again)), 0x0E)

    def test_lost_cable_is_reported_and_not_retried(self):
        peer = self.open()
        status, channel = self.connect()
        self.assertEqual(status, OK)
        peer.close()
        time.sleep(0.3)
        status, _ = self.read(channel, 1, 0)
        self.assertEqual(status, ERR_DEVICE_NOT_CONNECTED)
        self.assertEqual(self.lib.PassThruClose(self.device), OK)
        self.opened = False


class ConnectTests(NativeCase):
    def test_connect_sets_up_hs_can(self):
        peer = self.open()
        before = len(peer.commands)
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        self.assertEqual(peer.commands[before:], HS_SETUP + DEFAULT_FILTER)

    def test_connect_refusals(self):
        self.open()
        self.assertEqual(self.connect(protocol=J1850VPW)[0], ERR_PROTOCOL_ID_NOT_SUPPORTED)
        self.assertEqual(self.connect(baud=250000)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(1,))[0], ERR_BAUDRATE_NOT_SUPPORTED)  # single-wire CAN runs at 33333
        self.assertEqual(self.connect(pins=(12, 13))[0], ERR_PIN_NOT_SUPPORTED)  # CH-CAN: no setup is known
        self.assertEqual(self.connect(flags=0x100)[0], ERR_FLAG_NOT_SUPPORTED)
        self.assertEqual(self.connect(flags=0x800 | 0x100)[0], ERR_FLAG_NOT_SUPPORTED)
        status, _ = self.connect()
        self.assertEqual(status, OK)

    def test_connect_accepts_can_id_both(self):
        # CAN_ID_BOTH (0x800) is accepted: the cable is 11-bit only, so the flag changes nothing on the bus.
        self.open()
        status, channel = self.connect(flags=0x800)
        self.assertEqual(status, OK, self.last_error())
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)

    def test_can_id_both_still_refuses_29_bit_transmit(self):
        # The flag does not open 29-bit transmit: validateRaw refuses it on every channel.
        peer = self.peer()
        self.configure(peer, True)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect(flags=0x800)
        self.assertEqual(status, OK, self.last_error())
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 1], flags=0x100), ERR_FLAG_NOT_SUPPORTED)
        self.assertEqual(self.connect()[0], ERR_RESOURCE_CONFLICT)

    def test_disconnect_and_close_ask_the_adapter_to_stop_receiving(self):
        peer = self.open()
        status, channel = self.connect()
        self.assertEqual(status, OK)
        before = len(peer.commands)
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)
        self.assertEqual(peer.commands[before:], [b"\x82\x02"])
        # Closing with a channel still connected does the same; closing with none does not.
        self.assertEqual(self.connect()[0], OK)
        before = len(peer.commands)
        self.assertEqual(self.lib.PassThruClose(self.device), OK)
        self.opened = False
        self.assertEqual(peer.commands[before:], [b"\x82\x02"])

    def test_close_without_a_channel_sends_nothing_more(self):
        peer = self.open()
        before = len(peer.commands)
        self.assertEqual(self.lib.PassThruClose(self.device), OK)
        self.opened = False
        self.assertEqual(peer.commands[before:], [])

    def test_hs_connect_applies_the_initial_filter(self):
        peer = self.open()
        before = len(peer.commands)
        self.assertEqual(self.connect()[0], OK, self.last_error())
        self.assertEqual(peer.commands[before:], HS_SETUP + DEFAULT_FILTER)

    def test_filter_all_sets_both_masks_and_every_filter_to_zero(self):
        peer = self.peer()
        self.configure(peer, extra="HwFilterIds=ALL")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        before = len(peer.commands)
        self.assertEqual(self.connect()[0], OK, self.last_error())
        zeros = [bytes.fromhex("83 %02X 00 00 00 00" % slot) for slot in range(1, 9)]
        self.assertEqual(peer.commands[before:], HS_SETUP + [b"\x82\x02"] + zeros + [b"\x82\x01"])

    def test_pass_filter_outside_the_hardware_filter_is_traced(self):
        peer = self.peer()
        self.configure(peer)
        self.enable_trace()
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        status, channel = self.connect()
        self.assertEqual(status, OK, self.last_error())
        mask, keep1 = message(CAN, [0, 0, 0x07, 0xFF])
        pattern, keep2 = message(CAN, [0, 0, 0x01, 0x23])
        filter_id = c_uint32(0)
        self.assertEqual(self.lib.PassThruStartMsgFilter(channel, PASS_FILTER, byref(mask), byref(pattern),
                                                         byref(filter_id)), OK)
        pattern, keep3 = message(CAN, [0, 0, 0x07, 0xE8])
        self.assertEqual(self.lib.PassThruStartMsgFilter(channel, PASS_FILTER, byref(mask), byref(pattern),
                                                         byref(filter_id)), OK)
        self.lib.PassThruClose(self.device)
        self.opened = False
        text = self.trace_text()
        self.assertIn("ID 123 is not in the adapter's hardware filter", text)
        self.assertNotIn("ID 7E8 is not in", text)
        self.assertIn("HS-CAN initial filter 7E8 to 7ED", text)

    def test_reconnect_sends_the_whole_setup_again(self):
        peer = self.open()
        status, channel = self.connect()
        self.assertEqual(status, OK)
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)
        before = len(peer.commands)
        self.assertEqual(self.connect()[0], OK)
        self.assertEqual(peer.commands[before:], HS_SETUP + DEFAULT_FILTER)

    def test_hardware_filter_ids_use_config_mode_and_accept_a_silent_82_01(self):
        peer = self.peer()
        self.configure(peer, extra="HwFilterIds=7E8,7DF")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK)
        self.opened = True
        before = len(peer.commands)
        self.assertEqual(self.connect()[0], OK, self.last_error())
        commands = peer.commands[before + 4:]
        self.assertEqual(commands[0], b"\x82\x02")
        # Slots 1 and 2 are the masks (all 11 bits); slots 3 to 8 are the filters, the first ID filling the unused ones.
        self.assertEqual(commands[1], bytes.fromhex("83 01 FF 07 00 00"))
        self.assertEqual(commands[2], bytes.fromhex("83 02 FF 07 00 00"))
        self.assertEqual(commands[3], bytes.fromhex("83 03 E8 07 00 00"))
        self.assertEqual(commands[4], bytes.fromhex("83 04 DF 07 00 00"))
        self.assertEqual(commands[5], bytes.fromhex("83 05 E8 07 00 00"))
        self.assertEqual(commands[8], bytes.fromhex("83 08 E8 07 00 00"))
        self.assertEqual(commands[-1], b"\x82\x01")
        self.assertEqual(len(commands), 10)

    def test_rejected_setup_command_fails_the_connect(self):
        peer = self.open()
        peer.answer_mode_requests = False
        orig = peer._handle

        def reject(payload):
            if payload[0] == 0x8E and payload[1] == 0x01:
                peer.commands.append(bytes(payload))
                peer._send_payload(bytes([0x7F, 0x8E, 0x12]))
            else:
                orig(payload)
        peer._handle = reject
        status, _ = self.connect()
        self.assertNotEqual(status, OK)
        self.assertIn("rejected", self.last_error())


class BusSelectionTests(NativeCase):
    """HS-CAN, MS-CAN and single-wire CAN are chosen by their pins. A connect whose pins or rate do not match is refused
    before anything is sent to the adapter."""

    def open_buses(self):
        peer = self.peer()
        self.configure(peer, extra="")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        return peer

    def test_a_mixed_pin_list_or_a_wrong_rate_sends_nothing(self):
        peer = self.open_buses()
        before = len(peer.commands)
        self.assertEqual(self.connect(pins=(6, 3))[0], ERR_PIN_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(3, 11), baud=500000)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(1,), baud=95200)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(peer.commands[before:], [], "a refused bus must not touch the adapter")

    def test_medium_speed_setup(self):
        peer = self.open_buses()
        before = len(peer.commands)
        status, channel = self.connect(pins=(3, 11), baud=95200)
        self.assertEqual(status, OK, self.last_error())
        # 82 01 last: the setup leaves the module in normal mode, so a bus with no filters still receives.
        self.assertEqual(peer.commands[before:], [bytes.fromhex(x) for x in (
            "2022", "2024", "8E01", "81 08 02 35 01 01 01", "82 01")])
        config = (Config * 1)(Config(0x01, 0))
        self.assertEqual(self.lib.PassThruIoctl(channel, GET_CONFIG, byref(ConfigList(1, config)), None), OK)
        self.assertEqual(config[0].Value, 95200)
        config[0].Value = 500000
        self.assertEqual(self.lib.PassThruIoctl(channel, SET_CONFIG, byref(ConfigList(1, config)), None),
                         ERR_IOCTL_VALUE_NOT_SUPPORTED)

    def test_single_wire_setup(self):
        peer = self.open_buses()
        before = len(peer.commands)
        status, channel = self.connect(pins=(1,), baud=33333)
        self.assertEqual(status, OK, self.last_error())
        self.assertEqual(peer.commands[before:], [bytes.fromhex(x) for x in (
            "2021", "8403", "81 08 04 3C 03 03 03", "82 01")])

    def test_each_bus_has_its_own_rate_and_pins(self):
        self.open_buses()
        self.assertEqual(self.connect(pins=(3, 11), baud=500000)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(1,), baud=95200)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(6, 14), baud=95200)[0], ERR_BAUDRATE_NOT_SUPPORTED)
        self.assertEqual(self.connect(pins=(6, 3))[0], ERR_PIN_NOT_SUPPORTED)
        self.assertIn("must be", self.last_error())
        self.assertEqual(self.connect(pins=(11,), baud=95200)[0], OK)

    def test_switching_buses_resends_the_setup(self):
        peer = self.open_buses()
        status, channel = self.connect(pins=(3, 11), baud=95200)
        self.assertEqual(status, OK)
        self.assertEqual(self.connect(pins=(6, 14))[0], ERR_RESOURCE_CONFLICT)
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)
        before = len(peer.commands)
        self.assertEqual(self.connect()[0], OK)
        self.assertEqual(peer.commands[before:], HS_SETUP + DEFAULT_FILTER)

    def test_receive_on_a_selected_bus(self):
        peer = self.open_buses()
        status, channel = self.connect(pins=(3, 11), baud=95200)
        self.assertEqual(status, OK)
        self.pass_all(channel)
        peer.inject(0x201, [5, 6])
        status, got = self.read(channel, 1, 1000)
        self.assertEqual(got[0][3], bytes([0, 0, 0x02, 0x01, 5, 6]))


class SampleTrafficTests(NativeCase):
    def test_steady_traffic_is_received_on_ms_and_single_wire(self):
        # The simulator sends sample traffic at the vehicle's rates (63 and 65 frames a second) when the adapter is set to
        # MS-CAN or single-wire CAN. The driver receives it through its normal path, and every ID is one of the profile's.
        peer = self.peer(bus_traffic=True)
        self.configure(peer, extra="")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK, self.last_error())
        self.opened = True
        for pins, baud, low, high in (((3, 11), 95200, 0x200, 0x21E), ((1,), 33333, 0x300, 0x31F)):
            status, channel = self.connect(pins=pins, baud=baud)
            self.assertEqual(status, OK, self.last_error())
            self.pass_all(channel)
            status, got = self.read(channel, 40, 3000)
            self.assertEqual(len(got), 40)
            ids = [int.from_bytes(m[3][2:4], "big") for m in got]
            self.assertTrue(all(low <= i < high for i in ids), ids)
            self.assertEqual(self.lib.PassThruDisconnect(channel), OK)


class CanTests(NativeCase):
    def test_no_filter_means_no_messages(self):
        peer, channel = self.open_can()
        peer.inject(0x7E8, [1, 2, 3])
        time.sleep(0.1)
        self.assertEqual(self.read(channel, 1, 100)[0], ERR_BUFFER_EMPTY)

    def test_pass_and_block_filters(self):
        peer, channel = self.open_can()
        self.pass_all(channel)
        peer.inject(0x7E8, [0x41, 0x0C])
        status, got = self.read(channel, 1, 1000)
        self.assertEqual(status, OK)
        self.assertEqual(got[0][3], bytes([0, 0, 0x07, 0xE8, 0x41, 0x0C]))
        self.assertEqual(got[0][0], CAN)

        mask, k1 = message(CAN, [0xFF, 0xFF, 0xFF, 0xFF])
        pattern, k2 = message(CAN, [0, 0, 0x07, 0xE8])
        block = c_uint32(0)
        self.assertEqual(self.lib.PassThruStartMsgFilter(channel, BLOCK_FILTER, byref(mask), byref(pattern),
                                                         byref(block)), OK)
        peer.inject(0x7E8, [1])
        peer.inject(0x7E9, [2])
        status, got = self.read(channel, 2, 400)
        self.assertEqual([item[3] for item in got], [bytes([0, 0, 0x07, 0xE9, 2])])
        self.assertEqual(self.lib.PassThruStopMsgFilter(channel, block), OK)
        self.assertEqual(self.lib.PassThruStopMsgFilter(channel, block), 0x16)

    def test_receive_byte_order_setting(self):
        peer = self.peer(rx_id_big_endian=False)
        self.configure(peer)
        path = os.environ["OPCOM_DRIVER_CONFIG"]
        with open(path) as handle:
            text = handle.read().replace("RxIdByteOrder=le", "RxIdByteOrder=be")
        with open(path, "w") as handle:
            handle.write(text)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK)
        self.opened = True
        status, channel = self.connect()
        self.pass_all(channel)
        peer.inject(0x7E8, [9])
        # The driver is set to big endian and the peer sends little endian: the ID decodes as 0.
        # This is the failure item C1 warns about, and why the order is a setting.
        status, got = self.read(channel, 1, 1000)
        self.assertEqual(got[0][3][:4], bytes(4))

    def test_receive_byte_order_setting_le(self):
        peer = self.peer(rx_id_big_endian=False)
        self.configure(peer)
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), OK)
        self.opened = True
        status, channel = self.connect()
        self.pass_all(channel)
        peer.inject(0x7E8, [9])
        status, got = self.read(channel, 1, 1000)
        self.assertEqual(got[0][3], bytes([0, 0, 0x07, 0xE8, 9]))

    def test_transmit_is_refused_unless_enabled(self):
        peer, channel = self.open_can(transmit=False)
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 2, 0x3E]), ERR_MSG_NOT_ALLOWED)
        self.assertIn("AllowTransmit", self.last_error())
        time.sleep(0.1)
        self.assertEqual(peer.sent, [])
        mask, keep = message(CAN, [0, 0, 0, 0])
        self.assertEqual(self.lib.PassThruStartPeriodicMsg(channel, byref(mask), byref(c_uint32()), 20),
                         ERR_MSG_NOT_ALLOWED)

    def test_transmit_and_indication(self):
        peer, channel = self.open_can()
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 2, 0x3E], handle=5), OK)
        self.assertTrue(peer.wait_for(lambda: peer.sent))
        self.assertEqual(peer.sent, [(0x7DF, bytes([2, 0x3E]))])
        item, _ = self.read_until(channel, lambda m: m[1] & TX_INDICATION_SUCCESS)
        self.assertIsNotNone(item)
        self.assertEqual(item[2], 5)

    def test_echo_of_transmitted_frames(self):
        peer, channel = self.open_can()
        config = (Config * 1)(Config(ECHO_PHYSICAL_CHANNEL_TX, 1))
        listing = ConfigList(1, config)
        self.assertEqual(self.lib.PassThruIoctl(channel, SET_CONFIG, byref(listing), None), OK)
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 2, 0x3E]), OK)
        item, _ = self.read_until(channel, lambda m: m[1] & TX_MSG_TYPE)
        self.assertEqual(item[3], bytes([0, 0, 0x07, 0xDF, 2, 0x3E]))

    def test_dropped_ack_is_a_failed_transmit(self):
        peer, channel = self.open_can()
        peer.drop_acks = True
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 2, 0x3E], handle=7), OK)
        item, _ = self.read_until(channel, lambda m: m[1] & 0x200, timeout=3)
        self.assertIsNotNone(item, "TX_FAILED was not reported")
        self.assertEqual(item[2], 7)

    def test_invalid_messages(self):
        peer, channel = self.open_can()
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x08, 0x00, 1]), ERR_INVALID_MSG)
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07]), ERR_INVALID_MSG)
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF] + [0] * 9), ERR_INVALID_MSG)
        self.assertEqual(self.queue(channel, CAN, [0, 0, 0x07, 0xDF, 1], flags=0x100), ERR_FLAG_NOT_SUPPORTED)
        self.assertEqual(self.queue(channel, 0x200, [0, 0, 0x07, 0xDF, 1]), 0x15)
        self.assertEqual(peer.sent, [])

    def test_periodic_messages(self):
        peer, channel = self.open_can()
        msg, keep = message(CAN, [0, 0, 0x07, 0xDF, 2, 0x3E])
        pid = c_uint32(0)
        self.assertEqual(self.lib.PassThruStartPeriodicMsg(channel, byref(msg), byref(pid), 4), 0x0B)
        self.assertEqual(self.lib.PassThruStartPeriodicMsg(channel, byref(msg), byref(pid), 20), OK)
        self.assertTrue(peer.wait_for(lambda: len(peer.sent) >= 3))
        self.assertEqual(self.lib.PassThruStopPeriodicMsg(channel, pid), OK)
        time.sleep(0.15)
        count = len(peer.sent)
        time.sleep(0.15)
        self.assertEqual(len(peer.sent), count)
        self.assertEqual(self.lib.PassThruStopPeriodicMsg(channel, pid), 0x0D)

    def test_select_and_clear_rx(self):
        # The hardware filter is 7E8 to 7ED on HS-CAN; HwFilterIds=all lets the 0x100 frame through.
        peer, channel = self.open_can(extra="HwFilterIds=all")
        self.pass_all(channel)
        ids = (c_uint32 * 1)(channel.value)
        select = Select(1, 1, ids)
        self.assertEqual(self.lib.PassThruSelect(byref(select), 1, 50), ERR_BUFFER_EMPTY)
        peer.inject(0x100, [1])
        ids = (c_uint32 * 1)(channel.value)
        select = Select(1, 1, ids)
        self.assertEqual(self.lib.PassThruSelect(byref(select), 1, 1000), OK)
        self.assertEqual(select.ChannelCount, 1)
        self.assertEqual(self.lib.PassThruIoctl(channel, CLEAR_RX_QUEUE, None, None), OK)
        self.assertEqual(self.read(channel, 1, 0)[0], ERR_BUFFER_EMPTY)
        self.assertEqual(self.lib.PassThruIoctl(channel, CLEAR_MSG_FILTERS, None, None), OK)

    def test_ioctls_outside_the_supported_set_are_refused(self):
        # Each of these returns its own error and none is faked. Values from include/j2534.h. READ_PIN_VOLTAGE is the
        # 05.00 name of ID 3 (READ_VBATT in 04.04); it targets the device, not a channel.
        peer, channel = self.open_can()
        self.assertEqual(self.lib.PassThruIoctl(self.device, 0x03, None, byref(c_uint32())), ERR_NOT_SUPPORTED)
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x03, None, byref(c_uint32())), ERR_INVALID_DEVICE_ID)
        refused = [
            (0x05, ERR_IOCTL_ID_NOT_SUPPORTED),  # FAST_INIT on a CAN channel (SAE 7.4.5)
            (0x0C, ERR_IOCTL_ID_NOT_SUPPORTED),  # ADD_TO_FUNCT_MSG_LOOKUP_TABLE
            (0x0D, ERR_IOCTL_ID_NOT_SUPPORTED),  # DELETE_FROM_FUNCT_MSG_LOOKUP_TABLE
            (0x8004, ERR_NOT_SUPPORTED),         # START_REPEAT_MESSAGE
        ]
        for ioctl_id, error in refused:
            self.assertEqual(self.lib.PassThruIoctl(channel, ioctl_id, None, None), error, hex(ioctl_id))

    def test_config_discovery_and_unsupported_features(self):
        peer, channel = self.open_can()
        config = (Config * 1)(Config(0x01, 0))
        listing = ConfigList(1, config)
        self.assertEqual(self.lib.PassThruIoctl(channel, GET_CONFIG, byref(listing), None), OK)
        self.assertEqual(config[0].Value, 500000)
        config[0].Value = 250000
        self.assertEqual(self.lib.PassThruIoctl(channel, SET_CONFIG, byref(listing), None),
                         ERR_IOCTL_VALUE_NOT_SUPPORTED)
        config[0].Parameter = 0x7777
        self.assertEqual(self.lib.PassThruIoctl(channel, GET_CONFIG, byref(listing), None),
                         ERR_IOCTL_PARAM_ID_NOT_SUPPORTED)
        self.assertEqual(self.lib.PassThruIoctl(channel, FIVE_BAUD_INIT, None, None), ERR_IOCTL_ID_NOT_SUPPORTED)
        prog = c_uint32(0xFFFF)
        self.assertEqual(self.lib.PassThruIoctl(self.device, READ_PROG_VOLTAGE, None, byref(prog)), OK)
        self.assertEqual(prog.value, 0)
        self.assertEqual(self.lib.PassThruIoctl(self.device, READ_PROG_VOLTAGE, None, None), ERR_NULL_PARAMETER)
        pin = (c_uint32 * 1)(6)
        self.assertEqual(self.lib.PassThruSetProgrammingVoltage(self.device, Resource(1, 1, pin), 12000),
                         ERR_PIN_NOT_SUPPORTED)
        params = (Param * 2)(Param(6, 0x10000, 0), Param(3, 0x10000, 0))
        plist = ParamList(2, params)
        self.assertEqual(self.lib.PassThruIoctl(self.device, GET_DEVICE_INFO, None, byref(plist)), OK)
        self.assertEqual((params[0].Supported, params[1].Supported), (1, 0))
        proto = c_uint32(J1850VPW)
        self.assertEqual(self.lib.PassThruIoctl(self.device, GET_PROTOCOL_INFO, byref(proto), byref(plist)),
                         ERR_PROTOCOL_ID_NOT_SUPPORTED)

    def test_scan_does_not_touch_the_adapter(self):
        peer = self.peer()
        self.configure(peer)
        count = c_uint32(99)
        self.assertEqual(self.lib.PassThruScanForDevices(byref(count)), OK)
        self.assertEqual(count.value, 1)
        info = ctypes.create_string_buffer(120)
        self.assertEqual(self.lib.PassThruGetNextDevice(info), OK)
        self.assertTrue(info.value.startswith(b"OpCom"))
        self.assertEqual(peer.commands, [])


class IsoTests(NativeCase):
    def logical(self, channel, extended=False):
        desc = ChannelDescriptor(0, 0, (c_ubyte * 5)(0, 0, 0x07, 0xE8, 0), (c_ubyte * 5)(0, 0, 0x07, 0xE0, 0))
        logical = c_uint32(0)
        status = self.lib.PassThruLogicalConnect(channel, ISO15765_LOGICAL, 0, byref(desc), byref(logical))
        self.assertEqual(status, OK, self.last_error())
        return logical

    def iso_setup(self, **stub):
        peer, channel = self.open_can()
        ecu = EcuStub(peer, **stub)
        return peer, channel, self.logical(channel), ecu

    def request(self, logical, payload, handle=1):
        return self.queue(logical, ISO15765_LOGICAL, [0, 0, 0x07, 0xE0] + list(payload), handle=handle)

    def test_single_frame_request_and_response(self):
        peer, channel, logical, ecu = self.iso_setup()
        self.assertEqual(self.request(logical, [0x3E, 0x00]), OK)
        item, seen = self.read_until(logical, lambda m: m[1] == 0 and m[0] == ISO15765_LOGICAL)
        self.assertIsNotNone(item, seen)
        self.assertEqual(item[3], bytes([0, 0, 0x07, 0xE8, 0x7E, 0x00]))
        self.assertTrue(any(m[1] & TX_INDICATION_SUCCESS and m[2] == 1 for m in seen))
        self.assertEqual(peer.sent[0], (0x7E0, bytes([0x02, 0x3E, 0x00])))

    def test_multi_frame_response_gets_flow_control(self):
        peer, channel, logical, ecu = self.iso_setup()
        self.assertEqual(self.request(logical, [0x22, 0xF1, 0x90]), OK)
        item, seen = self.read_until(logical, lambda m: len(m[3]) > 6 and m[1] == 0)
        self.assertIsNotNone(item, seen)
        self.assertEqual(item[3], bytes([0, 0, 0x07, 0xE8]) + EcuStub.long_response())
        self.assertTrue(any(m[1] & START_OF_MESSAGE for m in seen))
        self.assertIn((0x7E0, bytes([0x30, 0x00, 0x00])), peer.sent)

    def test_multi_frame_response_with_blocks(self):
        peer, channel, logical, ecu = self.iso_setup()
        # Ask the ECU for blocks of two frames: this side's flow control carries the setting.
        config = (Config * 2)(Config(ISO15765_BS, 2), Config(ISO15765_STMIN, 1))
        self.assertEqual(self.lib.PassThruIoctl(logical, SET_CONFIG, byref(ConfigList(2, config)), None), OK)
        self.assertEqual(self.request(logical, [0x22, 0xF1, 0x90]), OK)
        item, seen = self.read_until(logical, lambda m: len(m[3]) > 6 and m[1] == 0)
        self.assertIsNotNone(item, seen)
        self.assertEqual(item[3], bytes([0, 0, 0x07, 0xE8]) + EcuStub.long_response())

    def test_multi_frame_request(self):
        peer, channel, logical, ecu = self.iso_setup(block_size=2, st_min=1)
        payload = bytes([0x2E] + list(range(1, 40)))
        self.assertEqual(self.request(logical, payload, handle=9), OK)
        self.assertTrue(peer.wait_for(lambda: ecu.received, 4))
        self.assertEqual(ecu.received[0], payload)
        item, _ = self.read_until(logical, lambda m: m[1] & TX_INDICATION_SUCCESS)
        self.assertEqual(item[2], 9)

    def test_programming_sequence_through_the_driver(self):
        # Session, security access, a 100-byte download in blocks of 30, the exit and a read back. Each request is its own
        # ISO 15765-2 exchange with the simulated ECU, and the blocks and the write are multi-frame requests.
        peer, channel, logical, ecu = self.iso_setup()
        handles = iter(range(1, 100))

        def exchange(payload):
            self.assertEqual(self.request(logical, payload, handle=next(handles)), OK)
            item, seen = self.read_until(logical, lambda m: m[1] == 0 and m[0] == ISO15765_LOGICAL)
            self.assertIsNotNone(item, seen)
            return bytes(item[3][4:])

        self.assertEqual(exchange([0x10, 0x02]), bytes([0x50, 0x02, 0x00, 0x32, 0x01, 0xF4]))
        seed = exchange([0x27, 0x01])[2:]
        self.assertEqual(len(seed), 2)
        # The simulator's sample key rule (sim/opcom_sim.py: SECURITY_MASK), not a vehicle's.
        self.assertEqual(exchange([0x27, 0x02] + [b ^ 0xA5 for b in seed]), bytes([0x67, 0x02]))
        size = 100
        image = bytes((i * 7) & 0xFF for i in range(size))
        self.assertEqual(exchange([0x34, 0x00, 0x44, 0x00, 0x10, 0x00, 0x00] + list(size.to_bytes(4, "big"))),
                         bytes([0x74, 0x20, 0x00, 0x20]))
        for block, start in enumerate(range(0, size, 30), start=1):
            self.assertEqual(exchange([0x36, block] + list(image[start:start + 30])), bytes([0x76, block]))
        self.assertEqual(exchange([0x37]), bytes([0x77]))
        self.assertEqual(ecu.memory, {0x00100000: image})
        readback = exchange([0x23, 0x44, 0x00, 0x10, 0x00, 0x00] + list(size.to_bytes(4, "big")))
        self.assertEqual(readback, bytes([0x63]) + image)

    def test_flow_control_timeout_fails_the_message(self):
        peer, channel = self.open_can()
        logical = self.logical(channel)
        self.assertEqual(self.request(logical, [0x2E] + [0] * 30, handle=3), OK)
        # No ECU answers the first frame. N_Bs is 1 s by default, so wait for the failure.
        item, _ = self.read_until(logical, lambda m: m[1] & 0x200, timeout=4)
        self.assertIsNotNone(item)
        self.assertEqual(item[2], 3)

    def test_no_flow_control_is_sent_when_transmit_is_off(self):
        peer, channel = self.open_can(transmit=False)
        logical = self.logical(channel)
        peer.inject(0x7E8, bytes([0x10, 0x14, 1, 2, 3, 4, 5, 6]))
        item, _ = self.read_until(logical, lambda m: m[1] & START_OF_MESSAGE)
        self.assertIsNotNone(item)
        time.sleep(0.1)
        self.assertEqual(peer.sent, [])

    def test_request_must_use_the_channel_address(self):
        peer, channel, logical, ecu = self.iso_setup()
        self.assertEqual(self.queue(logical, ISO15765_LOGICAL, [0, 0, 0x07, 0xDF, 0x3E]), ERR_INVALID_MSG)
        self.assertEqual(self.queue(logical, ISO15765_LOGICAL, [0, 0, 0x07, 0xE0]), ERR_INVALID_MSG)

    def test_logical_channel_rules(self):
        peer, channel = self.open_can()
        self.logical(channel)
        desc = ChannelDescriptor(0, 0, (c_ubyte * 5)(0, 0, 0x07, 0xE8, 0), (c_ubyte * 5)(0, 0, 0x07, 0xE1, 0))
        again = c_uint32(0)
        self.assertEqual(self.lib.PassThruLogicalConnect(channel, ISO15765_LOGICAL, 0, byref(desc), byref(again)), 0x18)
        wide = ChannelDescriptor(0x100, 0x100, (c_ubyte * 5)(0, 0, 0x07, 0xE9, 0), (c_ubyte * 5)(0, 0, 0x07, 0xE1, 0))
        self.assertEqual(self.lib.PassThruLogicalConnect(channel, ISO15765_LOGICAL, 0, byref(wide), byref(again)), 6)
        self.assertEqual(self.lib.PassThruLogicalConnect(channel, CAN, 0, byref(desc), byref(again)), 0x24)

    def test_iso_config(self):
        peer, channel, logical, ecu = self.iso_setup()
        config = (Config * 2)(Config(ISO15765_BS, 8), Config(ISO15765_STMIN, 0x14))
        listing = ConfigList(2, config)
        self.assertEqual(self.lib.PassThruIoctl(logical, SET_CONFIG, byref(listing), None), OK)
        config[0].Value = config[1].Value = 0
        self.assertEqual(self.lib.PassThruIoctl(logical, GET_CONFIG, byref(listing), None), OK)
        self.assertEqual((config[0].Value, config[1].Value), (8, 0x14))
        config[0].Value = 300
        self.assertEqual(self.lib.PassThruIoctl(logical, SET_CONFIG, byref(listing), None),
                         ERR_IOCTL_VALUE_NOT_SUPPORTED)
        # The configured block size is what this side asks for when it receives.
        config[0].Value = 3
        self.assertEqual(self.lib.PassThruIoctl(logical, SET_CONFIG, byref(listing), None), OK)
        peer.inject(0x7E8, bytes([0x10, 0x14, 1, 2, 3, 4, 5, 6]))
        self.assertTrue(peer.wait_for(lambda: peer.sent))
        self.assertEqual(peer.sent[0], (0x7E0, bytes([0x30, 3, 0x14])))

    def test_disconnect_physical_removes_logical(self):
        peer, channel, logical, ecu = self.iso_setup()
        self.assertEqual(self.lib.PassThruDisconnect(logical), 2)  # logical needs LogicalDisconnect
        self.assertEqual(self.lib.PassThruLogicalDisconnect(logical), OK)
        logical = self.logical(channel)
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)
        self.assertEqual(self.read(logical, 1, 0)[0], 2)


class FleetThroughDriverTests(NativeCase):
    # The simulator's fleet sends status frames on HS-CAN in real time. The driver's default hardware filter (7E8 to 7ED)
    # drops them; HwFilterIds=all lets them through, and then the driver receives every unit's IDs.
    FLEET_IDS = {0x0F0, 0x1A0, 0x1B0, 0x2C0, 0x3D0, 0x4A0}

    def test_the_default_filter_drops_the_status_frames(self):
        peer, channel = self.open_can()
        build_fleet(peer)
        self.pass_all(channel)
        self.assertTrue(peer.wait_for(lambda: peer.filtered >= 100, 3.0), peer.filtered)
        status, got = self.read(channel, 5, 200)
        self.assertEqual(got, [])

    def test_with_hwfilter_all_every_units_ids_arrive(self):
        peer, channel = self.open_can(extra="HwFilterIds=all")
        build_fleet(peer)
        self.pass_all(channel)
        time.sleep(1.0)
        status, got = self.read(channel, 300, 500)
        ids = {int.from_bytes(m[3][0:4], "big") & 0x7FF for m in got}
        self.assertEqual(ids, self.FLEET_IDS)
        self.assertGreaterEqual(len(got), 100)


class SettingsTests(NativeCase):
    def open_with(self, key, value):
        """Open with one ini key changed. The parser takes the first match, so the line is replaced."""
        peer = self.peer()
        self.configure(peer)
        path = os.environ["OPCOM_DRIVER_CONFIG"]
        with open(path) as handle:
            lines = handle.read().splitlines()
        replaced = [key + "=" + value if line.startswith(key + "=") else line for line in lines]
        if replaced == lines:
            replaced.append(key + "=" + value)
        with open(path, "w") as handle:
            handle.write("\n".join(replaced) + "\n")
        status = self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device))
        # A successful open must be closed in tearDown, even when the test was not expecting it to open.
        self.opened = status == OK
        return status

    def refused(self, key, value, word):
        status = self.open_with(key, value)
        self.assertEqual(status, ERR_OPEN_FAILED, (key, value))
        self.assertIn(word, self.last_error(), (key, value))
        self.tearDown()
        self.setUp()

    def test_invalid_values_are_refused_with_a_reason(self):
        self.refused("ChecksumMode", "bogus", "ChecksumMode")
        self.refused("RxIdByteOrder", "middle", "RxIdByteOrder")
        self.refused("HwFilterIds", "zzz", "HwFilterIds")
        self.refused("HwFilterIds", "800", "HwFilterIds")
        self.refused("HwFilterIds", "1,2,3,4,5,6,7", "at most 6")
        self.refused("FirmwareMin", "nonsense", "FirmwareMin")

    def test_bad_transport_and_timeout(self):
        self.refused("Transport", "pigeon", "invalid")
        self.refused("ReplyTimeout", "1", "invalid")
        self.refused("ByteGapUs", "5001", "ByteGapUs")
        self.refused("Name", "", "invalid")

    def test_byte_gap_limits_are_accepted(self):
        # 0 (separate writes, no pause) and 5000 (the top of the range) both open and run the init sequence.
        for value in ("0", "5000"):
            self.assertEqual(self.open_with("ByteGapUs", value), OK, (value, self.last_error()))
            self.opened = True
            self.assertEqual(self.lib.PassThruClose(self.device), OK)
            self.opened = False
            self.tearDown()
            self.setUp()

    def test_d2xx_latency_limits(self):
        self.refused("D2xxLatencyMs", "0", "D2xxLatencyMs")
        self.refused("D2xxLatencyMs", "256", "D2xxLatencyMs")
        # The value is only used by the d2xx transport; in range it opens over TCP as before.
        for value in ("1", "255"):
            self.assertEqual(self.open_with("D2xxLatencyMs", value), OK, (value, self.last_error()))
            self.opened = True
            self.assertEqual(self.lib.PassThruClose(self.device), OK)
            self.opened = False
            self.tearDown()
            self.setUp()

    def test_d2xx_transport_is_selected_and_refused_without_the_build_flag(self):
        # Transport=d2xx is a valid setting. A build without D2XX=1 refuses it; a D2XX=1 build fails
        # because FTDI's library is not installed on this host.
        status = self.open_with("Transport", "d2xx")
        self.assertEqual(status, ERR_DEVICE_NOT_CONNECTED)
        error = self.last_error()
        self.assertTrue("not built into this driver" in error or "is not installed" in error, error)

    def test_winusb_transport_is_selected_and_refused_off_windows_or_without_the_build_flag(self):
        # Transport=winusb is a valid setting. This Linux host has no WinUSB, so it refuses the transport
        # before any USB access; a Windows build without WINUSB=1 refuses it the same way.
        status = self.open_with("Transport", "winusb")
        self.assertEqual(status, ERR_DEVICE_NOT_CONNECTED)
        error = self.last_error()
        self.assertTrue("only available on Windows" in error or "not built into this driver" in error, error)

    def test_missing_config_file_is_reported(self):
        os.environ["OPCOM_DRIVER_CONFIG"] = os.path.join(self.tmp.name, "absent.ini")
        self.assertEqual(self.lib.PassThruOpen(b"J2534-1:OpCom", byref(self.device)), ERR_OPEN_FAILED)
        self.assertIn("not found", self.last_error())


class ConfigTests(NativeCase):
    logical = IsoTests.logical
    iso_setup = IsoTests.iso_setup
    request = IsoTests.request

    def config(self, channel, ioctl, parameter, value=0):
        entry = (Config * 1)(Config(parameter, value))
        status = self.lib.PassThruIoctl(channel, ioctl, byref(ConfigList(1, entry)), None)
        return status, entry[0].Value

    def test_iso_parameter_ranges(self):
        peer, channel, logical, ecu = self.iso_setup()
        accepted = [(0x22, 0), (0x22, 255), (0x22, 0xFFFF), (0x23, 0x7F), (0x23, 0xF1), (0x23, 0xFFFF),
                    (0x25, 3), (0x2B, 0xAA), (0x2E, 100000), (0x2F, 100000), (0x2A, 5), (0x2C, 5),
                    (0x2D, 5), (0x30, 5), (ISO15765_STMIN, 0xF9)]
        for parameter, value in accepted:
            self.assertEqual(self.config(logical, SET_CONFIG, parameter, value)[0], OK, (parameter, value))
            self.assertEqual(self.config(logical, GET_CONFIG, parameter)[1], value)
        rejected = [(0x22, 256), (0x23, 0x80), (0x23, 0xFA), (0x25, 256), (0x2B, 256), (0x2E, 0),
                    (0x2F, 0), (ISO15765_STMIN, 0x90), (ISO15765_BS, 256)]
        for parameter, value in rejected:
            self.assertEqual(self.config(logical, SET_CONFIG, parameter, value)[0],
                             ERR_IOCTL_VALUE_NOT_SUPPORTED, (parameter, value))
        self.assertEqual(self.config(logical, SET_CONFIG, 0x7777, 1)[0], ERR_IOCTL_PARAM_ID_NOT_SUPPORTED)
        # Physical channel parameters.
        self.assertEqual(self.config(channel, SET_CONFIG, ECHO_PHYSICAL_CHANNEL_TX, 2)[0],
                         ERR_IOCTL_VALUE_NOT_SUPPORTED)
        self.assertEqual(self.config(channel, SET_CONFIG, ISO15765_BS, 1)[0], ERR_IOCTL_PARAM_ID_NOT_SUPPORTED)

    def test_clear_operations_and_unsupported_ioctls(self):
        peer, channel, logical, ecu = self.iso_setup()
        self.assertEqual(self.lib.PassThruIoctl(logical, 0x07, None, None), OK)      # CLEAR_TX_QUEUE
        self.assertEqual(self.lib.PassThruIoctl(logical, 0x09, None, None), 0x0F)    # no periodic on a logical channel
        self.assertEqual(self.lib.PassThruIoctl(logical, 0x0A, None, None), 0x0F)    # no filters on a logical channel
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x09, None, None), OK)      # CLEAR_PERIODIC_MSGS
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x0F, None, None), OK)      # BUS_ON
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x0B, None, None), 0x0F)    # lookup table
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x08, byref(c_uint32()), None), 0x1C)
        self.assertEqual(self.lib.PassThruIoctl(channel, 0x8004, None, None), ERR_NOT_SUPPORTED)

    def test_small_read_buffer_keeps_the_rest_queued(self):
        # The hardware filter is 7E8 to 7ED on HS-CAN; HwFilterIds=all lets 0x100 and 0x101 through.
        peer, channel = self.open_can(extra="HwFilterIds=all")
        self.pass_all(channel)
        peer.inject(0x100, [1, 2, 3, 4, 5, 6])
        peer.inject(0x101, [7])
        time.sleep(0.2)
        small = (c_ubyte * 6)()
        big = (c_ubyte * 4128)()
        msgs = (Msg * 2)(
            Msg(CAN, 0, 0, 0, 0, 0, 0, ctypes.cast(small, c_void_p).value, 6),
            Msg(CAN, 0, 0, 0, 0, 0, 0, ctypes.cast(big, c_void_p).value, 4128))
        count = c_uint32(2)
        self.assertEqual(self.lib.PassThruReadMsgs(channel, msgs, byref(count), 0), 0x23)
        self.assertEqual(count.value, 1)
        self.assertEqual(msgs[0].DataLength, 6)
        status, got = self.read(channel, 4, 0)
        self.assertEqual([item[3][3] for item in got], [0x01])


class LegacyCase(Base):
    lib = None

    @classmethod
    def setUpClass(cls):
        if not (NATIVE and LEGACY):
            raise unittest.SkipTest("no --native and --legacy libraries")
        cls.lib = library(LEGACY)

    def test_04_04_iso15765_request_and_response(self):
        peer = self.peer()
        self.configure(peer)
        ecu = EcuStub(peer)
        self.assertEqual(self.lib.PassThruOpen(None, byref(self.device)), OK, self.last_error())
        self.opened = True
        channel = c_uint32(0)
        status = self.lib.PassThruConnect(self.device, ISO15765, 0, 500000, byref(channel))
        self.assertEqual(status, OK, self.last_error())

        def legacy(protocol, data, flags=0):
            m = Legacy(protocol, 0, flags, 0, len(data), 0)
            for i, byte in enumerate(data):
                m.Data[i] = byte
            return m
        mask = legacy(ISO15765, [0xFF, 0xFF, 0xFF, 0xFF])
        pattern = legacy(ISO15765, [0, 0, 0x07, 0xE8])
        flow = legacy(ISO15765, [0, 0, 0x07, 0xE0])
        filter_id = c_uint32(0)
        self.assertEqual(self.lib.PassThruStartMsgFilter(channel, FLOW_CONTROL_FILTER, byref(mask), byref(pattern),
                                                         byref(flow), byref(filter_id)), OK, self.last_error())
        request = legacy(ISO15765, [0, 0, 0x07, 0xE0, 0x22, 0xF1, 0x90])
        count = c_uint32(1)
        self.assertEqual(self.lib.PassThruWriteMsgs(channel, byref(request), byref(count), 2000), OK,
                         self.last_error())
        self.assertEqual(count.value, 1)
        deadline = time.time() + 4
        response = None
        while time.time() < deadline and response is None:
            out = Legacy()
            n = c_uint32(1)
            status = self.lib.PassThruReadMsgs(channel, byref(out), byref(n), 200)
            if n.value and out.DataSize > 8 and not out.RxStatus & (TX_INDICATION_SUCCESS | START_OF_MESSAGE):
                response = bytes(out.Data[:out.DataSize])
        self.assertEqual(response, bytes([0, 0, 0x07, 0xE8]) + EcuStub.long_response())
        self.assertEqual(self.lib.PassThruStopMsgFilter(channel, filter_id), OK)
        self.assertEqual(self.lib.PassThruDisconnect(channel), OK)


def main():
    global NATIVE, LEGACY
    parser = argparse.ArgumentParser()
    parser.add_argument("--native")
    parser.add_argument("--legacy")
    args, rest = parser.parse_known_args()
    NATIVE, LEGACY = args.native, args.legacy
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2)


if __name__ == "__main__":
    main()
