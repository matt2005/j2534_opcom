#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""A J2534 test application that runs against the simulated OP-COM adapter or a live one.

The driver is loaded through ctypes and called the way a J2534 application calls it, so the same
steps run against either target. Only the transport changes:

  sim   the simulated adapter in sim/opcom_sim.py, started here on a free loopback port. No hardware.
  live  a real OP-COM cable on the COM port or serial device named with --port.

    python3 tools/test_app.py --native build/linux/release/libopcom.so
    python3 tools/test_app.py --native opcom64.dll --target live --port COM3 --listen 5

The steps are: open, read the version, connect HS-CAN, listen for --listen seconds, then tester
present (3E 00) and read the identification DID (22 F1 90) over ISO 15765.

Safety on a live adapter: transmit is off unless --allow-transmit is given, and the app only sends
services 3E and 22. It never sets programming voltage and never writes to a module.

Results name their target. A sim pass checks the driver against the simulated replies. A live
result is what the adapter and the vehicle returned: a missing ECU reply is reported, not failed.
Exit status is 1 if any check failed.
"""

import argparse
import ctypes
import os
import sys
import tempfile
import time
from ctypes import byref, c_uint32, c_ubyte

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sim"))
from j2534 import (CAN, ChannelDescriptor, ISO15765_LOGICAL, OK, PASS_FILTER, Resource,  # noqa: E402
                   library, message, queue_messages, read_messages, read_until, write_driver_config)
from opcom_sim import EcuStub, RunningServer  # noqa: E402

# The only services this app sends. Both are reads or a session keep-alive; nothing here writes.
TESTER_PRESENT = 0x3E
READ_DATA_BY_IDENTIFIER = 0x22
IDENTIFICATION_DID = (0xF1, 0x90)
REQUEST_ID, RESPONSE_ID = 0x7E0, 0x7E8
DEVICE_NAME = b"J2534-1:OpCom"
BAUD = 500000
HS_CAN_PINS = (6, 14)


class App:
    def __init__(self, lib, target, label, listen, allow_transmit):
        self.lib = lib
        self.target = target
        self.label = label
        self.listen = listen
        self.allow_transmit = allow_transmit
        self.failures = 0
        self.counts = {"PASS": 0, "FAIL": 0, "INFO": 0, "SKIP": 0}
        self.device = c_uint32(0)
        self.channel = None
        self.logical = None

    # -- reporting ----------------------------------------------------------------------------

    def report(self, status, name, detail=""):
        self.counts[status] += 1
        if status == "FAIL":
            self.failures += 1
        print(f"[{status}] {self.target} {name}" + (f": {detail}" if detail else ""), flush=True)

    def last_error(self):
        text = ctypes.create_string_buffer(80)
        self.lib.PassThruGetLastError(text)
        return text.value.decode(errors="replace")

    # -- steps --------------------------------------------------------------------------------

    def run(self):
        print(f"Target: {self.label}", flush=True)
        if self.lib.PassThruOpen(DEVICE_NAME, byref(self.device)) != OK:
            self.report("FAIL", "open", self.last_error())
            return
        self.report("PASS", "open")
        try:
            self.version()
            if self.connect_can():
                self.listen_for_traffic()
                self.iso_requests()
        finally:
            if self.logical is not None:
                self.lib.PassThruLogicalDisconnect(self.logical)
            if self.channel is not None:
                self.lib.PassThruDisconnect(self.channel)
            self.lib.PassThruClose(self.device)

    def version(self):
        firmware = ctypes.create_string_buffer(80)
        dll = ctypes.create_string_buffer(80)
        api = ctypes.create_string_buffer(80)
        if self.lib.PassThruReadVersion(self.device, firmware, dll, api) != OK:
            self.report("FAIL", "read version", self.last_error())
            return
        text = firmware.value.decode(errors="replace")
        if self.target == "sim" and "1.70" not in text:
            self.report("FAIL", "read version", f"expected firmware 1.70 from the simulator, got {text!r}")
        else:
            self.report("PASS", "read version",
                        f"{text}; DLL {dll.value.decode(errors='replace')}, API {api.value.decode()}")

    def connect_can(self):
        pins = (c_uint32 * len(HS_CAN_PINS))(*HS_CAN_PINS)
        resources = Resource(1, len(HS_CAN_PINS), pins)
        channel = c_uint32(0)
        status = self.lib.PassThruConnect(self.device, CAN, 0, BAUD, resources, byref(channel))
        if status != OK:
            self.report("FAIL", "connect HS-CAN", self.last_error())
            return False
        self.channel = channel
        self.report("PASS", "connect HS-CAN", f"pins {HS_CAN_PINS[0]}/{HS_CAN_PINS[1]} at {BAUD} baud")
        return True

    def listen_for_traffic(self):
        mask, keep_mask = message(CAN, [0, 0, 0, 0])
        pattern, keep_pattern = message(CAN, [0, 0, 0, 0])
        filter_id = c_uint32(0)
        if self.lib.PassThruStartMsgFilter(self.channel, PASS_FILTER, byref(mask), byref(pattern),
                                           byref(filter_id)) != OK:
            self.report("FAIL", "listen", self.last_error())
            return
        seen = 0
        deadline = time.time() + self.listen
        while time.time() < deadline:
            seen += sum(1 for _, status, _, _ in read_messages(self.lib, self.channel, 8, 100)[1] if status == 0)
        note = "the simulator sends no traffic of its own" if self.target == "sim" else "no traffic is required"
        self.report("INFO", "listen", f"{seen} received frames in {self.listen:g} s ({note})")

    def iso_requests(self):
        if not self.allow_transmit:
            self.report("SKIP", "tester present", "transmit is off; rerun with --allow-transmit")
            self.report("SKIP", "read identification", "transmit is off; rerun with --allow-transmit")
            return
        desc = ChannelDescriptor(0, 0, (c_ubyte * 5)(0, 0, 0x07, 0xE8, 0), (c_ubyte * 5)(0, 0, 0x07, 0xE0, 0))
        logical = c_uint32(0)
        if self.lib.PassThruLogicalConnect(self.channel, ISO15765_LOGICAL, 0, byref(desc), byref(logical)) != OK:
            self.report("FAIL", "ISO 15765 channel", self.last_error())
            return
        self.logical = logical
        self.request(TESTER_PRESENT, [0x00], "tester present", 0x7E,
                     expected=bytes([0x7E, 0x00]) if self.target == "sim" else None)
        self.request(READ_DATA_BY_IDENTIFIER, list(IDENTIFICATION_DID), "read identification", 0x62,
                     expected=EcuStub.long_response() if self.target == "sim" else None)

    def request(self, service, parameters, name, reply_service, expected):
        if service not in (TESTER_PRESENT, READ_DATA_BY_IDENTIFIER):
            raise ValueError(f"service {service:#04x} is not allowed in this app")
        address = [0, 0, REQUEST_ID >> 8, REQUEST_ID & 0xFF]
        if queue_messages(self.lib, self.logical, ISO15765_LOGICAL, address + [service] + list(parameters),
                          handle=1) != OK:
            self.report("FAIL", name, self.last_error())
            return
        item, _ = read_until(self.lib, self.logical,
                             lambda m: m[0] == ISO15765_LOGICAL and m[1] == 0 and len(m[3]) > 4
                             and m[3][4] == reply_service)
        if item is None:
            if self.target == "sim":
                self.report("FAIL", name, "no reply from the simulated ECU")
            else:
                self.report("INFO", name, "no reply: no ECU answered on this bus")
            return
        reply = item[3][4:]
        if expected is None:
            self.report("INFO", name, f"{len(reply)} bytes: {reply.hex(' ')}")
        elif reply == expected:
            self.report("PASS", name, reply.hex(" "))
        else:
            self.report("FAIL", name, f"expected {expected.hex(' ')}, got {reply.hex(' ')}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--native", required=True,
                    help="path to the 05.00 library (libopcom.so, opcom32.dll or opcom64.dll)")
    ap.add_argument("--target", choices=("sim", "live"), default="sim", help="sim (default) or live")
    ap.add_argument("--port", help="live only: the COM port (COM3) or serial device (/dev/ttyUSB0)")
    ap.add_argument("--listen", type=float, default=3.0, help="seconds to listen for traffic (default 3)")
    ap.add_argument("--allow-transmit", action="store_true",
                    help="live only: send the tester-present and read requests. The simulator always allows it.")
    args = ap.parse_args(argv)

    if args.target == "live" and not args.port:
        ap.error("--target live needs --port")
    if not args.listen > 0:
        ap.error("--listen must be above zero")
    allow_transmit = args.target == "sim" or args.allow_transmit

    server = RunningServer(setup=lambda adapter: EcuStub(adapter, REQUEST_ID, RESPONSE_ID)) \
        if args.target == "sim" else None
    try:
        with tempfile.TemporaryDirectory() as directory:
            if server:
                transport, address = "tcp", server.port
                label = f"simulated adapter, no hardware (127.0.0.1:{server.port})"
            else:
                transport, address = "com", args.port
                label = f"LIVE adapter on {args.port}, transmit {'on' if allow_transmit else 'off'}"
            os.environ["OPCOM_DRIVER_CONFIG"] = write_driver_config(
                os.path.join(directory, "opcom.ini"), transport, address, allow_transmit=allow_transmit)
            app = App(library(args.native), args.target, label, args.listen, allow_transmit)
            app.run()
    finally:
        if server:
            server.close()

    print(f"{app.counts['PASS']} passed, {app.failures} failed, {app.counts['INFO']} for information, "
          f"{app.counts['SKIP']} skipped")
    return 1 if app.failures else 0


if __name__ == "__main__":
    sys.exit(main())
