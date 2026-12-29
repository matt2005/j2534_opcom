// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../opcom/protocol.h"
#include "../platform/platform.h"
#include <string>
#include <vector>

struct Settings {
    std::string name;
    std::string transport;
    std::string host;
    std::string com;
    std::string d2xxSerial;
    unsigned port;
    unsigned baud;
    unsigned replyTimeout;
    // [opcom]
    std::string firmwareMin;
    opcom::ChecksumMode checksum;
    opcom::IdByteOrder idOrder;
    std::vector<unsigned> hardwareFilterIds;
    // HwFilterIds=all: both masks and all filters 0 (every ID passes) instead of the default HS-CAN initial filter.
    bool hardwareFilterAll;
    bool allowTransmit;
    // Microseconds between the bytes of a frame; the cable needs them in separate writes.
    unsigned byteGapUs;
    // Transport=d2xx and Transport=winusb: the FTDI latency timer in milliseconds, 1 to 255. D2xxSerial is the
    // cable's serial for both transports.
    unsigned d2xxLatencyMs;
    // [logging] BusFrames: also write the raw payload of every received bus frame (0x91) to the frames log.
    bool logBusFrames;
};

extern const void *moduleAnchor;
// Reads the selected opcom.ini. Throws std::runtime_error with the reason when a value is invalid.
Settings loadSettings();
