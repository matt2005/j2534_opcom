#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The J2534 API through ctypes: constants, structures and load(), shared by the tests and tools/test_app.py.

The structures follow the 05.00 layouts, packed where the header packs them. Nothing is loaded until
load() is called.
"""

import ctypes
import os
import time
from ctypes import POINTER, byref, c_char_p, c_int32, c_uint32, c_ubyte, c_void_p

OK = 0
ERR_NOT_SUPPORTED = 1
ERR_PROTOCOL_ID_NOT_SUPPORTED = 3
ERR_FLAG_NOT_SUPPORTED = 6
ERR_DEVICE_NOT_CONNECTED = 8
ERR_INVALID_MSG = 0x0A
ERR_BUFFER_EMPTY = 0x10
ERR_PIN_NOT_SUPPORTED = 0x13
ERR_RESOURCE_CONFLICT = 0x14
ERR_MSG_NOT_ALLOWED = 0x17
ERR_BAUDRATE_NOT_SUPPORTED = 0x19
ERR_IOCTL_PARAM_ID_NOT_SUPPORTED = 0x1E
ERR_OPEN_FAILED = 0x22
ERR_IOCTL_VALUE_NOT_SUPPORTED = 5
ERR_IOCTL_ID_NOT_SUPPORTED = 0x0F
ERR_INVALID_DEVICE_ID = 0x1A
ERR_NULL_PARAMETER = 0x04

CAN = 5
ISO15765 = 6          # 04.04 only
ISO15765_LOGICAL = 0x200
J1850VPW = 1
PASS_FILTER = 1
BLOCK_FILTER = 2
FLOW_CONTROL_FILTER = 3
GET_CONFIG, SET_CONFIG = 1, 2
CLEAR_RX_QUEUE = 8
CLEAR_MSG_FILTERS = 0x0A
FIVE_BAUD_INIT = 4
READ_PROG_VOLTAGE = 0x0E
GET_DEVICE_INFO = 0x800C
GET_PROTOCOL_INFO = 0x800D
ISO15765_BS, ISO15765_STMIN, ISO15765_PAD_VALUE = 0x1E, 0x1F, 0x2B
ECHO_PHYSICAL_CHANNEL_TX = 0x31
START_OF_MESSAGE = 0x02
TX_INDICATION_SUCCESS = 0x08
TX_MSG_TYPE = 0x01


class Msg(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("ProtocolID", c_uint32), ("MsgHandle", c_uint32), ("RxStatus", c_uint32),
                ("TxFlags", c_uint32), ("Timestamp", c_uint32), ("DataLength", c_uint32),
                ("ExtraDataIndex", c_uint32), ("DataBuffer", c_void_p), ("DataBufferSize", c_uint32)]


class Legacy(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("ProtocolID", c_uint32), ("RxStatus", c_uint32), ("TxFlags", c_uint32),
                ("Timestamp", c_uint32), ("DataSize", c_uint32), ("ExtraDataIndex", c_uint32),
                ("Data", c_ubyte * 4128)]


class Resource(ctypes.Structure):
    _fields_ = [("Connector", c_uint32), ("NumOfResources", c_uint32), ("ResourceListPtr", POINTER(c_uint32))]


class ChannelDescriptor(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("LocalTxFlags", c_uint32), ("RemoteTxFlags", c_uint32),
                ("LocalAddress", c_ubyte * 5), ("RemoteAddress", c_ubyte * 5)]


class Config(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("Parameter", c_uint32), ("Value", c_uint32)]


class ConfigList(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("NumOfParams", c_uint32), ("ConfigPtr", POINTER(Config))]


class Param(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("Parameter", c_uint32), ("Value", c_uint32), ("Supported", c_uint32)]


class ParamList(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("NumOfParams", c_uint32), ("ParamPtr", POINTER(Param))]


class Select(ctypes.Structure):
    _fields_ = [("ChannelCount", c_uint32), ("ChannelThreshold", c_uint32), ("ChannelList", POINTER(c_uint32))]


def library(path):
    """The J2534 library with its calling convention: __stdcall on Windows (J2534_CALL), C elsewhere."""
    return ctypes.WinDLL(path) if os.name == "nt" else ctypes.CDLL(path)


def load(path):
    lib = library(path)
    for name in ("PassThruOpen", "PassThruClose", "PassThruDisconnect", "PassThruReadMsgs",
                 "PassThruGetLastError", "PassThruIoctl", "PassThruStopMsgFilter"):
        getattr(lib, name).restype = c_int32
    return lib


def message(protocol, data, flags=0, handle=0):
    buffer = (c_ubyte * 4128)(*data)
    msg = Msg(protocol, handle, 0, flags, 0, len(data), 0, ctypes.cast(buffer, c_void_p).value, 4128)
    return msg, buffer


def queue_messages(lib, channel, protocol, data, flags=0, handle=0):
    """Queue one message on a channel and return the J2534 status."""
    msg, keep = message(protocol, data, flags, handle)
    count = c_uint32(1)
    return lib.PassThruQueueMsgs(channel, byref(msg), byref(count))


def read_messages(lib, channel, count, timeout):
    """Read up to count messages. Returns (status, [(protocol, rx status, handle, data)]); data starts with
    the 4-byte CAN ID for CAN and ISO 15765 messages."""
    msgs = (Msg * count)()
    buffers = []
    for m in msgs:
        buffer = (c_ubyte * 4128)()
        buffers.append(buffer)
        m.DataBuffer = ctypes.cast(buffer, c_void_p).value
        m.DataBufferSize = 4128
    n = c_uint32(count)
    status = lib.PassThruReadMsgs(channel, msgs, byref(n), timeout)
    out = [(msgs[i].ProtocolID, msgs[i].RxStatus, msgs[i].MsgHandle, bytes(buffers[i][:msgs[i].DataLength]))
           for i in range(n.value)]
    return status, out


def read_until(lib, channel, predicate, timeout=3.0):
    """Read in short steps until predicate(item) is true for one message. Returns (item or None, all seen)."""
    deadline = time.time() + timeout
    seen = []
    while time.time() < deadline:
        status, got = read_messages(lib, channel, 8, 50)
        seen.extend(got)
        for item in got:
            if predicate(item):
                return item, seen
    return None, seen


def write_driver_config(path, transport, address, checksum="length", rx_order="be", allow_transmit=True,
                        reply_timeout=500, extra=""):
    """Write an opcom.ini for the driver. transport is "tcp" (address is the port on 127.0.0.1) or "com"
    (address is the COM port or serial device). The caller points OPCOM_DRIVER_CONFIG at the file."""
    lines = ["[device]", "Name=OpCom", "ReplyTimeout=%d" % reply_timeout]
    if transport == "tcp":
        lines += ["Transport=tcp", "Host=127.0.0.1", "Port=%d" % address]
    else:
        lines += ["Transport=com", "COM=%s" % address]
    lines += ["[opcom]", "FirmwareMin=1.59", "ChecksumMode=%s" % checksum, "RxIdByteOrder=%s" % rx_order,
              "AllowTransmit=%d" % (1 if allow_transmit else 0)]
    if extra:
        lines.append(extra)
    with open(path, "w") as handle:
        handle.write("\n".join(lines) + "\n")
    return path
