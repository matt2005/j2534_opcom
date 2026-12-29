#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""A simulated OP-COM adapter and vehicle bus, so the driver can run with no hardware.

Run it as a server, then point the driver at it with Transport=tcp and the same Port:

    python3 sim/opcom_sim.py --port 23200

The wire rules follow docs/opcom-protocol.md, which comes from the FW 1.70 model and simulator in
a previous private project. It has no timing, no CAN controller and no bus. Whatever the sources leave open (the
receive ID byte order, the 82 01 reply, the checksum framing) is a setting here, so a run states which
assumption it makes. A pass shows the driver agrees with those documents. It does not show that an
adapter, a cable or a vehicle behaves that way.
"""

import argparse
import os
import socket
import struct
import sys
import threading
import time

DEFAULT_PORT = 23200

# The second byte of 82: the CAN controller's request mode (docs/opcom-protocol.md, Filters and mode requests).
MODES = {1: "normal", 2: "configuration", 3: "loopback"}


def frame_bytes(payload, with_length=True):
    head = struct.pack("<H", len(payload)) + bytes(payload)
    if with_length:
        return head + bytes([sum(head) & 0xFF])
    return head + bytes([sum(payload) & 0xFF])


def read_frame(connection):
    """Read one whole adapter frame from a client socket, as the raw bytes (length, payload, checksum)."""
    buffer = bytearray()
    while len(buffer) < 2 or len(buffer) < buffer[0] + (buffer[1] << 8) + 3:
        chunk = connection.recv(256)
        if not chunk:
            break
        buffer.extend(chunk)
    return bytes(buffer)


# The bus the last 20 xx channel select chose: 21 is single-wire CAN, 23 HS-CAN and 24 MS-CAN (the driver's busSetup).
BUS_SELECT = {0x21: "ls", 0x23: "hs", 0x24: "ms"}
# Steady traffic on the two other buses, at the rates seen on a vehicle (docs/bring-up.md): about 63 frames
# a second over 30 IDs on MS-CAN, about 65 over 31 on single-wire CAN. The IDs and data are sample values, not the
# vehicle's. HS-CAN has none: its traffic is what the simulated ECU sends.
TRAFFIC_PROFILES = {"ms": (63, tuple(range(0x200, 0x21E))), "ls": (65, tuple(range(0x300, 0x31F)))}


class PeriodicSource:
    """Frames round-robin over ids, one every 1/rate seconds, counted from the moment active(adapter) became true.
    A frame is sent only while the CAN module is in normal mode. Time that passes in another mode is skipped, not sent
    later, so a pause does not turn into a burst. payload(index) gives the data of frame number index."""

    def __init__(self, rate, ids, active, payload=None):
        self.rate = rate
        self.ids = ids
        self.active = active
        self.payload = payload or (lambda index: bytes([index & 0xFF, 0, 0, 0, 0, 0, 0, 0]))
        self._on = False
        self._start = 0.0
        self._index = 0

    def poll(self, adapter, now):
        if not self.active(adapter):
            self._on = False
            return
        if not self._on:
            self._on, self._start, self._index = True, now, 0
        due = int((now - self._start) * self.rate)
        while self._index < due:
            if adapter.mode == "normal":
                adapter.inject(self.ids[self._index % len(self.ids)], self.payload(self._index))
            self._index += 1


class BusTraffic:
    """The sample traffic of --bus-traffic: one PeriodicSource per bus in TRAFFIC_PROFILES, each active only while the
    adapter is set to its bus."""

    def __init__(self):
        self.sources = [PeriodicSource(rate, ids, lambda adapter, bus=bus: adapter.bus == bus)
                        for bus, (rate, ids) in TRAFFIC_PROFILES.items()]

    def poll(self, adapter, now):
        for source in self.sources:
            source.poll(adapter, now)


class Adapter:
    """The adapter's replies, with no socket. Bytes come in through receive(); replies go out through
    the sink given to attach(). The vehicle is the list of nodes in handlers: each is called with
    (adapter, id, data) for every transmitted frame, and answers by calling inject()."""

    def __init__(self, version=(1, 0x70), checksum_with_length=True, rx_id_big_endian=True,
                 answer_mode_requests=True, silent=False, ignore_first=0, reject_bursts=False, bus_traffic=False):
        self.version = version
        self.checksum_with_length = checksum_with_length
        self.rx_id_big_endian = rx_id_big_endian
        self.answer_mode_requests = answer_mode_requests
        self.silent = silent
        self.ignore_first = ignore_first  # the first N commands get no reply: a cable that is still starting up
        # Off by default. A chunk of two or more bytes is a burst to the cable, but over TCP the simulator cannot tell a
        # burst from bytes that TCP merged: with the rule on, the driver's paced writes (one byte, then a pause) were
        # rejected in 38 end-to-end tests. Turn it on only where a test sends a burst on purpose.
        self.reject_bursts = reject_bursts
        self.wedged = False               # set by wedge(): the adapter says nothing at all, as when it locks up
        self.mode = "normal"              # 82 01 normal, 82 02 configuration, 82 03 loopback
        self.bus = "hs"                   # the bus the last channel select chose (BUS_SELECT)
        self.traffic = BusTraffic() if bus_traffic else None
        self.broadcasts = []              # PeriodicSource objects of the ECUs (EcuStub broadcast=), on HS-CAN
        self.masks = [0, 0]               # 83 slots 1 and 2: receive masks RXM0 and RXM1 (0 passes every ID)
        self.filters = [0] * 6            # 83 slots 3 to 8: filters RXF0 to RXF5, 11-bit IDs
        self.commands = []           # every payload received, in order
        self.sent = []               # (can id, data) of every 0x90 frame
        self.handlers = []           # vehicle nodes, called with (adapter, id, data) on each 0x90 frame
        self.bad_frames = 0
        self.bursts = 0
        self.filtered = 0            # bus frames the receive filter dropped, or that arrived outside normal mode
        self.drop_acks = False
        self._sink = None
        self._buffer = bytearray()
        self._lock = threading.Lock()

    def attach(self, sink):
        self._sink = sink

    def receive(self, chunk):
        if self.checksum_with_length and self.reject_bursts and len(chunk) > 1:
            # The cable takes one byte per write. A frame, or any other run of bytes, that arrives in one
            # write is a burst: the cable answers 7F 7F 00 and drops what it has, so the driver must write one byte at a time.
            self.bursts += 1
            self._buffer.clear()
            self._send_payload(bytes([0x7F, 0x7F, 0x00]))
            return
        self._buffer.extend(chunk)
        if not self.checksum_with_length:
            # Without a length the adapter cannot tell where a frame ends; it waits for a pause in the
            # bytes (end_of_burst). The driver writes a frame one byte at a time, so a chunk is not a frame.
            return
        self._parse()

    def poll_traffic(self, now):
        """Called by the pump with the time: sends the sample traffic (if the option is on) and the ECUs' broadcasts that
        are due."""
        if self.traffic is not None:
            self.traffic.poll(self, now)
        for source in self.broadcasts:
            source.poll(self, now)

    def end_of_burst(self):
        """The line has been quiet: in payload-only mode every buffered byte is one command."""
        if not self.checksum_with_length:
            self._parse()

    def _parse(self):
        while True:
            payload = self._take()
            if payload is None:
                break
            self._handle(payload)

    def accepts(self, can_id):
        """The CAN controller's receive filter: in normal mode a frame is kept when (ID xor filter) and mask is 0
        for one of the filters of its buffer. Buffer 0 has RXM0 and RXF0 and RXF1; buffer 1 has RXM1 and RXF2 to RXF5.
        A mask of 0 compares nothing, so the power-on state passes every ID."""
        if self.mode != "normal":
            return False
        buffers = ((self.masks[0], self.filters[0:2]), (self.masks[1], self.filters[2:6]))
        return any(((can_id ^ value) & mask) == 0 for mask, values in buffers for value in values)

    def inject(self, can_id, data):
        if not self.accepts(can_id):
            self.filtered += 1
            return
        order = ">I" if self.rx_id_big_endian else "<I"
        self._send_payload(bytes([0x91]) + struct.pack(order, can_id) + bytes([len(data)]) + bytes(data))

    # -- framing ------------------------------------------------------------------------------

    def _take(self):
        buffer = self._buffer
        if len(buffer) < 2:
            return None
        size = buffer[0] | (buffer[1] << 8)
        if not self.checksum_with_length:
            # The PC application's form: 00 00 as the length. The adapter cannot tell where the
            # frame ends, so this mode takes every buffered byte as one command.
            size = len(buffer) - 3
        if size < 1 or len(buffer) < size + 3:
            return None
        frame = bytes(buffer[:size + 3])
        del buffer[:size + 3]
        payload = frame[2:2 + size]
        if self.checksum_with_length:
            ok = (sum(frame[:2 + size]) & 0xFF) == frame[2 + size]
        else:
            ok = frame[0] == 0 and frame[1] == 0 and (sum(payload) & 0xFF) == frame[2 + size]
        if not ok:
            self.bad_frames += 1
            # The cable answers a damaged frame 7F 7F 00 with length framing, 7F 7F 7F with payload-only framing.
            self._send_payload(bytes([0x7F, 0x7F, 0x00 if self.checksum_with_length else 0x7F]))
            return None
        return payload

    def wedge(self):
        """The adapter locks up: no reply and no frame from now on (bench, docs/opcom-protocol.md)."""
        self.wedged = True

    def _send_raw(self, data):
        if self.wedged:
            return
        with self._lock:
            if self._sink is not None:
                try:
                    self._sink(data)
                except OSError:
                    pass

    def _send_payload(self, payload):
        self._send_raw(frame_bytes(payload))

    # -- commands -----------------------------------------------------------------------------

    def _handle(self, payload):
        self.commands.append(bytes(payload))
        if self.silent or self.wedged or len(self.commands) <= self.ignore_first:
            return
        command = payload[0]
        if command == 0x82 and len(payload) > 1 and payload[1] in MODES:
            self.mode = MODES[payload[1]]
        if command == 0x20 and len(payload) > 1 and payload[1] in BUS_SELECT:
            self.bus = BUS_SELECT[payload[1]]
        if command == 0xAA:
            self._send_payload(bytes([0xEA, self.version[0], self.version[1]]))
        elif command == 0xAB:
            self._send_payload(bytes([0xEB]) + b"OI123456-1234")
        elif command == 0x82 and len(payload) > 1 and payload[1] in (1, 3):
            if self.answer_mode_requests:
                self._send_payload(bytes([0xC2, payload[1], 0]))
        elif command == 0x81 and len(payload) > 1 and payload[1] > 0x0A:
            self._send_payload(bytes([0x7F, 0x81, 0x12]))
        elif command in (0x20, 0x73, 0x74, 0x81, 0x82, 0x83, 0x84, 0x8E, 0xAC, 0x90):
            if len(payload) > 1:
                third = payload[1]
            else:
                third = (1 + 0 + command) & 0xFF  # frame checksum of a one-byte command
            if command == 0x83 and len(payload) == 6:
                self._set_filter(payload[1], struct.unpack("<I", payload[2:6])[0])
            code = 0x60 if command == 0x20 else (0x40 + command) & 0xFF
            # D0 comes after the frame is sent (docs/opcom-protocol.md), so it goes out before anything the
            # bus sends back: an ECU cannot answer a request that is not on the bus yet.
            if not (command == 0x90 and self.drop_acks):
                self._send_payload(bytes([code, third, 0]))
            if command == 0x90:
                self._transmit(payload)
        elif command == 0x3E:
            # Sent first by the original OP-COM software on hardware (docs/opcom-protocol.md); the driver does not send it.
            self._send_payload(bytes([0x7E, 0x3F, 0x00]))
        else:
            self._send_payload(bytes([0x7F, command, 0x12]))

    def _set_filter(self, slot, can_id):
        """83 <slot> <id u32 LE>: slots 1 and 2 are the masks, 3 to 8 the filters (docs/opcom-protocol.md, Filters)."""
        value = can_id & 0x7FF
        if slot == 1:
            self.masks[0] = value
        elif slot == 2:
            self.masks[1] = value
        elif 3 <= slot <= 8:
            self.filters[slot - 3] = value

    def _transmit(self, payload):
        can_id = struct.unpack("<I", payload[1:5])[0]
        length = payload[5]
        data = bytes(payload[6:6 + length])
        self.sent.append((can_id, data))
        for handler in list(self.handlers):
            handler(self, can_id, data)


def pump(adapter, connection, stopped):
    """Pass one client's bytes to the adapter until the client disconnects or stopped() is true."""
    connection.settimeout(0.02)
    adapter.attach(connection.sendall)
    while not stopped():
        adapter.poll_traffic(time.monotonic())
        try:
            chunk = connection.recv(256)
        except socket.timeout:
            adapter.end_of_burst()
            continue
        except OSError:
            return
        if not chunk:
            return
        adapter.receive(chunk)


class Peer(Adapter):
    """An Adapter on a loopback socket for tests in this process. It accepts one client, on a free port."""

    def __init__(self, **options):
        super().__init__(**options)
        self._server = socket.socket()
        self._server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._server.bind(("127.0.0.1", 0))
        self._server.listen(1)
        self.port = self._server.getsockname()[1]
        self._connection = None
        self._stop = False
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def close(self):
        self._stop = True
        for sock in (self._connection, self._server):
            try:
                if sock:
                    sock.close()
            except OSError:
                pass
        self._thread.join(timeout=2)

    def _serve(self):
        try:
            connection, _ = self._server.accept()
        except OSError:
            return
        self._connection = connection
        pump(self, connection, lambda: self._stop)

    def wait_for(self, predicate, timeout=3.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if predicate():
                return True
            time.sleep(0.005)
        return predicate()


def serve(host="127.0.0.1", port=DEFAULT_PORT, options=None, setup=None, stopped=None, ready=None):
    """Accept clients one at a time until stopped() is true. Each client gets a new Adapter, built with
    options and given to setup(adapter) before it is used. ready, if given, is called with the bound
    port, which lets a caller use port 0."""
    stopped = stopped or (lambda: False)
    options = options or {}
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
        # SO_REUSEADDR lets a restarted server rebind quickly on POSIX. Windows would let a second
        # server share the port, so it is left off there.
        if os.name != "nt":
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((host, port))
        server.listen(1)
        if ready:
            ready(server.getsockname()[1])
        while not stopped():
            server.settimeout(0.2)
            try:
                connection, _ = server.accept()
            except socket.timeout:
                continue
            with connection:
                adapter = Adapter(**options)
                if setup:
                    setup(adapter)
                pump(adapter, connection, stopped)


class RunningServer:
    """serve() on a thread, for a caller in this process. The port is free unless given, and is in
    .port once the constructor returns. close() stops the server and waits for the thread."""

    def __init__(self, options=None, setup=None, host="127.0.0.1", port=0):
        self._stop = threading.Event()
        self.port = None
        ready = threading.Event()

        def on_ready(bound):
            self.port = bound
            ready.set()

        self._thread = threading.Thread(target=serve, daemon=True, kwargs={
            "host": host, "port": port, "options": options, "setup": setup,
            "stopped": self._stop.is_set, "ready": on_ready,
        })
        self._thread.start()
        if not ready.wait(5):
            raise RuntimeError("the simulated adapter did not start")

    def close(self):
        self._stop.set()
        self._thread.join(timeout=3)


# The simulated ECU answers the services Caruspex sends on CAN (see EcuStub). The values below are sample values made up
# for the simulator; they are not a vehicle's data (docs/simulator.md).
OBD_PIDS = {
    0x04: b"\x40",        # engine load
    0x05: b"\x5A",        # engine coolant temperature
    0x0B: b"\x65",        # intake manifold absolute pressure
    0x0C: b"\x1A\xF8",    # engine speed
    0x0D: b"\x3C",        # vehicle speed
    0x0F: b"\x40",        # intake air temperature
    0x11: b"\x30",        # throttle position
    0x2F: b"\x80",        # fuel tank level
    0x42: b"\x33\x80",    # control module voltage
    0x46: b"\x3C",        # ambient air temperature
}
MODE9_INFO = {
    0x02: b"SIMULATEDVIN00001",        # VIN, 17 bytes
    0x04: b"SIMCAL0000000001",         # calibration ID, 16 bytes
    0x06: b"\x00\x00\x00\x01",         # calibration verification number, 4 bytes
    0x0A: b"SIMULATED ECU".ljust(20),  # ECU name, 20 bytes
}
UDS_DIDS = {
    0xF187: b"SIMPART00001",
    0xF18C: b"SIMSERIAL00001",
    0xF190: bytes(range(1, 18)),
    0xF191: b"SIMHW01",
    0xF195: b"SIMSW01",
}


def negative_response(sid, code):
    return bytes([0x7F, sid, code])


def support_bitmap(supported, base=0):
    """The four bytes that answer a supported-PID request for base+1 to base+0x20 (ISO 15031-5). Bit 0x01 says the
    next range has supported entries: it is also the bit for entry base+0x20."""
    value = 0
    for entry in supported:
        if base < entry <= base + 0x20:
            value |= 1 << (base + 0x20 - entry)
    if any(entry > base + 0x20 for entry in supported):
        value |= 1
    return value.to_bytes(4, "big")


def dtc_answer(mode, codes):
    """Modes 03, 07 and 0A: the number of codes, then each code as two bytes. CAN carries the count (ISO 15031-5)."""
    return bytes([mode + 0x40, len(codes)]) + b"".join(code.to_bytes(2, "big") for code in codes)


# UDS programming model. The seed, the key rule and the memory are sample values for the simulator only. The key rule is
# not any vehicle's, and nothing here is evidence about a real control unit (docs/simulator.md).
PROGRAMMING_SESSION = 0x02
SECURITY_SEED = b"\x12\x34"
SECURITY_MASK = 0xA5                 # key = seed XOR mask, byte by byte
MAX_BLOCK_LENGTH = 0x0020            # maxNumberOfBlockLength in the 74 reply: a 36 request is at most 32 bytes (30 data)
ERASE_MEMORY = 0xFF00
ROUTINE_IDS = (ERASE_MEMORY, 0x0203)


def split_address_and_size(alfid, body):
    """body is a memory address then a memory size. The high nibble of alfid is the length of the size and the low
    nibble the length of the address (ISO 14229-1). Returns (address, size, rest of body), or None if it does not fit."""
    address_length, size_length = alfid & 0x0F, alfid >> 4
    if address_length == 0 or size_length == 0 or len(body) < address_length + size_length:
        return None
    address = int.from_bytes(body[:address_length], "big")
    size = int.from_bytes(body[address_length:address_length + size_length], "big")
    return address, size, bytes(body[address_length + size_length:])


class EcuStub:
    """A simulated ECU on ISO 15765-2 transport. It answers OBD-II modes 01, 02, 03, 04, 06, 07, 09 and 0A, and these UDS
    services: 10, 11, 14, 19, 1A, 22, 23, 27, 28, 2E, 31, 34, 36, 37, 3D, 3E and 85. A physical request arrives on
    request_id; a functional request (OBD-II) on functional_id. Both are answered on response_id. A physical service the
    model does not cover gets 7F <sid> 11. A functional request that the ECU cannot answer gets no reply (ISO 14229-1).

    The programming services follow the order of ISO 14229-1: a download (34) needs the programming session (02) and
    security access; blocks (36) need an open download and the next block counter; the exit (37) needs every byte.
    Security access uses SECURITY_SEED and SECURITY_MASK. A reset (11) returns the ECU to the start state; nothing reboots.

    dtcs: (code, status) pairs. Status 0x08 is confirmed (mode 03 and UDS 19 02 lists it), 0x04 pending (mode 07).
    permanent: codes for mode 0A. Mode 04 and UDS 14 clear dtcs, not permanent (as on most vehicles).
    freeze: (trigger code, {pid: data}) for the one stored freeze frame, frame 0 (mode 02). None: no freeze frame.
    A multi-frame request from the tester is reassembled; a 2E write is stored in received.

    Several stubs can share one adapter, each with its own request_id, dids, obd and broadcast: build_fleet makes the
    fleet. A physical request is answered only by the stub with that request_id. A functional request (7DF) is answered by
    every stub that supports the service, and OBD-II only by a stub with obd set."""

    @staticmethod
    def long_response():
        """The answer to 22 F1 90: 62 F1 90 and 17 bytes (20 bytes, so it is a multi-frame answer)."""
        return bytes([0x62, 0xF1, 0x90]) + bytes(range(1, 18))

    def __init__(self, peer, request_id=0x7E0, response_id=0x7E8, functional_id=0x7DF, block_size=0, st_min=0,
                 dtcs=(), permanent=(), dids=None, obd=True, broadcast=None, freeze=None):
        self.peer = peer
        self.request_id = request_id
        self.response_id = response_id
        self.functional_id = functional_id
        self.block_size = block_size
        self.st_min = st_min
        self.dtcs = list(dtcs)
        self.permanent = list(permanent)
        self.freeze = freeze
        self.dids = UDS_DIDS if dids is None else dids   # the identification the ECU answers 22 with
        self.obd = obd                                   # False: the ECU ignores OBD-II requests, as most do
        # broadcast=(can_id, rate): the ECU sends a status frame on HS-CAN that many times a second, with a counter byte.
        self.broadcast = None
        if broadcast:
            can_id, rate = broadcast
            self.broadcast = PeriodicSource(rate, (can_id,), lambda adapter: adapter.bus == "hs")
            peer.broadcasts.append(self.broadcast)
        self.session = 0x01
        self.unlocked = False
        self.seed = None
        self.failed_keys = 0
        self.download = None         # the transfer in progress: address, size, data so far, next block counter
        self.memory = {}             # address -> bytes, from 37 (download) and 3D (write), read back by 23
        self.comm_control = 0x00
        self.dtc_setting = 0x01
        self._services = {
            0x10: self._session, 0x11: self._reset, 0x14: self._clear_dtcs, 0x19: self._read_dtcs,
            0x1A: self._identification, 0x22: self._read_did, 0x23: self._read_memory, 0x27: self._security,
            0x28: self._communication, 0x2E: self._write_did, 0x31: self._routine, 0x34: self._request_download,
            0x36: self._transfer_data, 0x37: self._transfer_exit, 0x3D: self._write_memory,
            0x3E: self._tester_present, 0x85: self._dtc_setting,
        }
        self.received = []
        self.flow_control_frames = []
        self._rx = None
        self._pending = None
        self._fc_block = 0
        peer.handlers.append(self.on_frame)

    def on_frame(self, peer, can_id, data):
        # No module is simulated on MS-CAN or single-wire CAN, so a request on those buses gets no reply.
        if not data or getattr(peer, "bus", "hs") != "hs":
            return
        if can_id == self.functional_id:
            # A functional request is a single frame. The tester's flow control goes to request_id, never here.
            if data[0] >> 4 == 0:
                self._request(bytes(data[1:1 + (data[0] & 0x0F)]), functional=True)
            return
        if can_id != self.request_id:
            return
        kind = data[0] >> 4
        if kind == 0:
            self._request(bytes(data[1:1 + (data[0] & 0x0F)]))
        elif kind == 1:
            size = ((data[0] & 0x0F) << 8) | data[1]
            self._rx = [size, bytearray(data[2:8]), 1]
            peer.inject(self.response_id, bytes([0x30, self.block_size, self.st_min]))
        elif kind == 2 and self._rx:
            self._rx[1].extend(data[1:8])
            self._rx[2] += 1
            if len(self._rx[1]) >= self._rx[0]:
                self._request(bytes(self._rx[1][:self._rx[0]]))
                self._rx = None
            elif self.block_size and (self._rx[2] - 1) % self.block_size == 0:
                peer.inject(self.response_id, bytes([0x30, self.block_size, self.st_min]))
        elif kind == 3:
            self.flow_control_frames.append(bytes(data))
            self._fc_block = data[1]
            if self._pending:
                self._send_consecutive()

    def _request(self, message, functional=False):
        if not message or (message[0] < 0x10 and not self.obd):
            return
        response = self._obd(message) if message[0] < 0x10 else self._uds(message)
        # A functional request gets no negative response (ISO 14229-1), so a service the ECU lacks is silent there.
        if response is None or (functional and response[0] == 0x7F):
            return
        self._respond(response)

    def _respond(self, response):
        if len(response) <= 7:
            self.peer.inject(self.response_id, bytes([len(response)]) + response)
            return
        self.peer.inject(self.response_id, bytes([0x10 | (len(response) >> 8), len(response) & 0xFF]) + response[:6])
        self._pending = [response, 6, 1]

    def _freeze_frame(self, pid, frame):
        # Mode 02 answers the one stored freeze frame. PID 02 is the code that stored it; the other PIDs are its values.
        if self.freeze is None or frame != 0:
            return None
        code, values = self.freeze
        if pid == 0x02:
            return bytes([0x42, 0x02, 0x00]) + code.to_bytes(2, "big")
        if pid in (0x00, 0x20, 0x40):
            return bytes([0x42, pid, 0x00]) + support_bitmap(values, pid)
        data = values.get(pid)
        return None if data is None else bytes([0x42, pid, 0x00]) + data

    def _obd(self, message):
        mode = message[0]
        if mode == 0x01 and len(message) == 2:
            pid = message[1]
            if pid in (0x00, 0x20, 0x40):
                return bytes([0x41, pid]) + support_bitmap(OBD_PIDS, pid)
            data = OBD_PIDS.get(pid)
            return None if data is None else bytes([0x41, pid]) + data
        if mode == 0x02 and len(message) == 3:
            return self._freeze_frame(message[1], message[2])
        if mode == 0x03 and len(message) == 1:
            return dtc_answer(0x03, [code for code, status in self.dtcs if status & 0x08])
        if mode == 0x04 and len(message) == 1:
            self.dtcs = []
            return b"\x44"
        if mode == 0x06 and message[1:] == b"\x00":
            return b"\x46\x00" + support_bitmap((), 0)
        if mode == 0x07 and len(message) == 1:
            return dtc_answer(0x07, [code for code, status in self.dtcs if status & 0x04])
        if mode == 0x09 and len(message) == 2:
            if message[1] == 0x00:
                return b"\x49\x00" + support_bitmap(MODE9_INFO, 0)
            info = MODE9_INFO.get(message[1])
            return None if info is None else bytes([0x49, message[1], 0x01]) + info
        if mode == 0x0A and len(message) == 1:
            return dtc_answer(0x0A, self.permanent)
        return None

    def _uds(self, message):
        handler = self._services.get(message[0])
        # A service the model does not cover gets serviceNotSupported (29, 2A, 2C, 2F, 35, 38, 83, 84, 86, 87 and any
        # other id). That is a stated limit of the simulator, not what the ECU of a vehicle would answer.
        if handler is None:
            return negative_response(message[0], 0x11)
        return handler(message)

    def _gate(self, message, programming=False, unlocked=False):
        """The session and security checks for one service, in the order ISO 14229-1 gives them."""
        sid = message[0]
        if programming and self.session != PROGRAMMING_SESSION:
            return negative_response(sid, 0x7F)
        if unlocked and not self.unlocked:
            return negative_response(sid, 0x33)
        return None

    def _session(self, message):
        if len(message) != 2:
            return negative_response(0x10, 0x13)
        if message[1] not in (0x01, 0x02, 0x03):
            return negative_response(0x10, 0x12)
        self.session = message[1]
        self.download = None
        return bytes([0x50, message[1], 0x00, 0x32, 0x01, 0xF4])

    def _reset(self, message):
        if len(message) != 2:
            return negative_response(0x11, 0x13)
        if message[1] not in (0x01, 0x02, 0x03):
            return negative_response(0x11, 0x12)
        # No reboot is simulated. A reset puts the session, the security state and any transfer back to the start.
        self.session, self.unlocked, self.seed, self.failed_keys, self.download = 0x01, False, None, 0, None
        return bytes([0x51, message[1]])

    def _clear_dtcs(self, message):
        if message[1:] != b"\xFF\xFF\xFF":
            return negative_response(0x14, 0x31)
        self.dtcs = []
        return b"\x54"

    def _read_dtcs(self, message):
        if len(message) != 3 or message[1] != 0x02:
            return negative_response(0x19, 0x12)
        # Each record is the code, a failure-type byte (0x00 here) and the status: four bytes (ISO 14229-1).
        records = b"".join(code.to_bytes(2, "big") + bytes([0x00, status])
                           for code, status in self.dtcs if status & message[2])
        return b"\x59\x02\xFF" + records

    def _identification(self, message):
        if message[1:] != b"\x80":
            return negative_response(0x1A, 0x12)
        return b"\x5A\x80" + b"SIMULATED OP-COM ECU"

    def _read_did(self, message):
        if len(message) < 3 or len(message) % 2 == 0:
            return negative_response(0x22, 0x13)
        out = b"\x62"
        for i in range(1, len(message), 2):
            did = (message[i] << 8) | message[i + 1]
            if did not in self.dids:
                return negative_response(0x22, 0x31)
            out += message[i:i + 2] + self.dids[did]
        return out

    def _read_memory(self, message):
        if len(message) < 2:
            return negative_response(0x23, 0x13)
        parsed = split_address_and_size(message[1], message[2:])
        if parsed is None or parsed[2]:
            return negative_response(0x23, 0x13)
        address, size, _ = parsed
        for base, blob in self.memory.items():
            if size and base <= address and address + size <= base + len(blob):
                return b"\x63" + blob[address - base:address - base + size]
        return negative_response(0x23, 0x31)

    def _security(self, message):
        if len(message) < 2:
            return negative_response(0x27, 0x13)
        sub = message[1]
        if sub == 0x00:
            return negative_response(0x27, 0x12)
        if sub % 2 == 1:
            # An odd sub-function asks for a seed. After unlocking, the seed is zero (ISO 14229-1).
            if len(message) != 2:
                return negative_response(0x27, 0x13)
            seed = bytes(len(SECURITY_SEED)) if self.unlocked else SECURITY_SEED
            self.seed = None if self.unlocked else SECURITY_SEED
            return bytes([0x67, sub]) + seed
        # An even sub-function sends the key for the last seed. A seed is used once, right or wrong.
        if self.seed is None:
            return negative_response(0x27, 0x24)
        key = bytes(b ^ SECURITY_MASK for b in self.seed)
        self.seed = None
        if message[2:] == key:
            self.unlocked = True
            self.failed_keys = 0
            return bytes([0x67, sub])
        self.failed_keys += 1
        return negative_response(0x27, 0x36 if self.failed_keys >= 3 else 0x35)

    def _communication(self, message):
        if len(message) != 2:
            return negative_response(0x28, 0x13)
        sub = message[1] & 0x7F
        if sub > 0x03:
            return negative_response(0x28, 0x12)
        self.comm_control = sub
        # The control is recorded only. Nothing is switched on the simulated bus.
        return None if message[1] & 0x80 else bytes([0x68, sub])

    def _write_did(self, message):
        # The simulator has no write protection: any identifier is accepted and the write is kept in received.
        if len(message) < 4:
            return negative_response(0x2E, 0x13)
        self.received.append(bytes(message))
        return b"\x6E" + message[1:3]

    def _routine(self, message):
        if len(message) < 4:
            return negative_response(0x31, 0x13)
        sub = message[1]
        routine = (message[2] << 8) | message[3]
        if sub not in (0x01, 0x02, 0x03):
            return negative_response(0x31, 0x12)
        if routine not in ROUTINE_IDS:
            return negative_response(0x31, 0x31)
        if sub == 0x01:
            gate = self._gate(message, programming=True, unlocked=routine == ERASE_MEMORY)
            if gate:
                return gate
            if routine == ERASE_MEMORY:
                self.memory = {}
        return bytes([0x71, sub]) + message[2:4] + b"\x00"

    def _tester_present(self, message):
        if len(message) != 2:
            return negative_response(0x3E, 0x13)
        if message[1] & 0x7F != 0x00:
            return negative_response(0x3E, 0x12)
        # Bit 0x80 suppresses the positive response (suppressPosRspMsgIndicationBit).
        return None if message[1] & 0x80 else b"\x7E\x00"

    def _request_download(self, message):
        gate = self._gate(message, programming=True, unlocked=True)
        if gate:
            return gate
        if len(message) < 3:
            return negative_response(0x34, 0x13)
        if message[1] != 0x00:
            return negative_response(0x34, 0x31)
        parsed = split_address_and_size(message[2], message[3:])
        if parsed is None or parsed[2]:
            return negative_response(0x34, 0x13)
        address, size, _ = parsed
        if size == 0:
            return negative_response(0x34, 0x31)
        self.download = {"address": address, "size": size, "data": bytearray(), "next": 1}
        return bytes([0x74, 0x20]) + MAX_BLOCK_LENGTH.to_bytes(2, "big")

    def _transfer_data(self, message):
        gate = self._gate(message, programming=True)
        if gate:
            return gate
        if self.download is None:
            return negative_response(0x36, 0x24)
        if len(message) < 2 or len(message) > MAX_BLOCK_LENGTH:
            return negative_response(0x36, 0x13)
        sequence = message[1]
        if sequence != self.download["next"]:
            return negative_response(0x36, 0x73)
        data = message[2:]
        if len(self.download["data"]) + len(data) > self.download["size"]:
            return negative_response(0x36, 0x31)
        self.download["data"].extend(data)
        self.download["next"] = (sequence + 1) & 0xFF
        return bytes([0x76, sequence])

    def _transfer_exit(self, message):
        gate = self._gate(message, programming=True)
        if gate:
            return gate
        if len(message) != 1:
            return negative_response(0x37, 0x13)
        if self.download is None or len(self.download["data"]) != self.download["size"]:
            return negative_response(0x37, 0x24)
        self.memory[self.download["address"]] = bytes(self.download["data"])
        self.download = None
        return b"\x77"

    def _write_memory(self, message):
        gate = self._gate(message, programming=True, unlocked=True)
        if gate:
            return gate
        if len(message) < 2:
            return negative_response(0x3D, 0x13)
        parsed = split_address_and_size(message[1], message[2:])
        if parsed is None:
            return negative_response(0x3D, 0x13)
        address, size, data = parsed
        if size == 0 or len(data) != size:
            return negative_response(0x3D, 0x13)
        self.memory[address] = data
        return b"\x7D"

    def _dtc_setting(self, message):
        if len(message) != 2:
            return negative_response(0x85, 0x13)
        sub = message[1] & 0x7F
        if sub not in (0x01, 0x02):
            return negative_response(0x85, 0x12)
        self.dtc_setting = sub
        return None if message[1] & 0x80 else bytes([0xC5, sub])

    def _send_consecutive(self):
        response, position, sequence = self._pending
        while position < len(response):
            chunk = response[position:position + 7]
            self.peer.inject(self.response_id, bytes([0x20 | (sequence & 0x0F)]) + chunk)
            position += 7
            sequence += 1
            if self._fc_block and (sequence - 1) % self._fc_block == 0 and position < len(response):
                self._pending = [response, position, sequence]
                return
        self._pending = None
        self._fc_block = 0


# The simulated fleet: the control units Caruspex asks for, at the request addresses it uses; each answers on request + 8.
# Only the engine answers OBD-II, as on most vehicles. broadcast is (CAN ID, frames a second) on HS-CAN. The identities and
# rates are sample values, not a vehicle's (docs/simulator.md). Each rate is set below the hardware filter's 300 a second
# limit together with the others (about 105 a second in all).
FLEET = (
    {"name": "engine", "request": 0x7E0, "obd": True, "broadcast": (0x0F0, 40), "dids": UDS_DIDS,
     "dtcs": ((0x0301, 0x08), (0x0420, 0x04)), "freeze": (0x0301, OBD_PIDS)},
    {"name": "gearbox", "request": 0x7E1, "obd": False, "broadcast": (0x1A0, 20), "dids": {
        0xF187: b"SIMGBX00001", 0xF18C: b"SIMGBXSERIAL01", 0xF191: b"SIMGBXHW01", 0xF195: b"SIMGBXSW01"}},
    {"name": "abs", "request": 0x760, "obd": False, "broadcast": (0x1B0, 20), "dids": {
        0xF187: b"SIMABS00001", 0xF18C: b"SIMABSSERIAL01", 0xF191: b"SIMABSHW01", 0xF195: b"SIMABSSW01"}},
    {"name": "airbag", "request": 0x737, "obd": False, "broadcast": (0x2C0, 10), "dids": {
        0xF187: b"SIMAIR00001", 0xF18C: b"SIMAIRSERIAL01", 0xF191: b"SIMAIRHW01", 0xF195: b"SIMAIRSW01"}},
    {"name": "instruments", "request": 0x720, "obd": False, "broadcast": (0x3D0, 10), "dids": {
        0xF187: b"SIMINS00001", 0xF18C: b"SIMINSSERIAL01", 0xF191: b"SIMINSHW01", 0xF195: b"SIMINSSW01"}},
    {"name": "climate", "request": 0x744, "obd": False, "broadcast": (0x4A0, 5), "dids": {
        0xF187: b"SIMCLI00001", 0xF18C: b"SIMCLISERIAL01", 0xF191: b"SIMCLIHW01", 0xF195: b"SIMCLISW01"}},
)


def build_fleet(peer, broadcast=True):
    """Adds the FLEET control units to peer and returns them. broadcast=False leaves out their status frames."""
    return [EcuStub(peer, request_id=spec["request"], response_id=spec["request"] + 8, dids=spec["dids"],
                    obd=spec["obd"], broadcast=spec["broadcast"] if broadcast else None,
                    dtcs=spec.get("dtcs", ()), freeze=spec.get("freeze"))
            for spec in FLEET]


def parse_version(text):
    """'1.70' -> (1, 0x70). The minor number is BCD, as the AA reply gives it."""
    major, _, minor = text.partition(".")
    try:
        return int(major), int(minor, 16)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a version like 1.70: {text!r}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1", help="address to listen on (default 127.0.0.1)")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT, help="TCP port (default 23200, the driver default)")
    ap.add_argument("--version", type=parse_version, default=(1, 0x70), help="firmware reported by AA (default 1.70)")
    ap.add_argument("--checksum", choices=("length", "payload"), default="length",
                    help="framing the adapter accepts (default length, as the model and simulator)")
    ap.add_argument("--rx-id", choices=("be", "le"), default="be", help="byte order of received IDs (default be)")
    ap.add_argument("--silent-mode-requests", action="store_true",
                    help="do not reply to 82 01 and 82 03 (the cable replies C2 01 00 and C2 03 00; the 1.70 simulator did not)")
    ap.add_argument("--silent", action="store_true", help="send nothing at all, as a dead adapter would")
    ap.add_argument("--drop-acks", action="store_true", help="accept 90 frames but never confirm them")
    ap.add_argument("--no-ecu", action="store_true", help="no ECU on the simulated bus")
    ap.add_argument("--ecus", choices=("fleet", "engine"), default="fleet",
                    help="control units on the bus: fleet (six, as FLEET lists them) or engine (the one engine ECU)")
    ap.add_argument("--no-broadcast", action="store_true", help="the control units send no status frames on HS-CAN")
    ap.add_argument("--bus-traffic", action="store_true",
                    help="steady sample traffic on MS-CAN and single-wire CAN when the adapter is set to them")
    args = ap.parse_args(argv)

    options = {
        "version": args.version,
        "checksum_with_length": args.checksum == "length",
        "rx_id_big_endian": args.rx_id == "be",
        "answer_mode_requests": not args.silent_mode_requests,
        "silent": args.silent,
        "bus_traffic": args.bus_traffic,
    }

    def setup(adapter):
        adapter.drop_acks = args.drop_acks
        if args.no_ecu:
            return
        if args.ecus == "engine":
            EcuStub(adapter)
        else:
            build_fleet(adapter, broadcast=not args.no_broadcast)

    print(f"SIMULATED OP-COM adapter on {args.host}:{args.port}. Not hardware. Ctrl+C to stop.", flush=True)
    try:
        serve(args.host, args.port, options, setup)
    except KeyboardInterrupt:
        print("\nStopped.")
    except OSError as e:
        print(f"opcom_sim: cannot listen on {args.host}:{args.port}: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
