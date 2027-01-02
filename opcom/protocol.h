// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// The OP-COM adapter's wire protocol: framing and command builders. Pure functions, no I/O.
// What each command does and how well it is known is in docs/opcom-protocol.md.
namespace opcom {

typedef std::vector<unsigned char> Bytes;

// Longest payload either side sends: a 0x91 frame with eight data bytes is 14, the 0xAB identity
// reply 14. A length above this is taken as lost framing.
static const unsigned MAX_PAYLOAD = 32;

enum ChecksumMode {
    // The sum covers the two length bytes and the payload. The firmware model and simulator do this.
    ChecksumWithLength,
    // The sum covers the payload only, with `00 00` as the length. An earlier reading of the decompiled PC
    // application; the decode (2027-01-02) shows the application writes the payload length. The cable does
    // not speak this form (item C9), so the mode has no hardware support.
    ChecksumPayloadOnly
};

enum IdByteOrder { IdBigEndian, IdLittleEndian };

Bytes encodeFrame(const Bytes &payload, ChecksumMode mode);

// Splits the adapter's byte stream into payloads. The stream has no start marker, so after a bad
// length or checksum the parser drops one byte and looks again.
class FrameParser {
  public:
    FrameParser()
        : badChecksums_(0), desyncs_(0) {
    }
    void feed(const unsigned char *data, size_t size);
    bool next(Bytes &payload);
    unsigned badChecksums() const {
        return badChecksums_;
    }
    unsigned desyncs() const {
        return desyncs_;
    }

  private:
    Bytes buffer_;
    unsigned badChecksums_;
    unsigned desyncs_;
};

// Commands.
Bytes transmitCommand(uint32_t id, const unsigned char *data, unsigned length);
Bytes filterSlotCommand(unsigned slot, uint32_t id);
// 0x82 <mode>: the CAN module's mode request. 02 is configuration mode (the module does not receive), 01 is normal
// mode (it receives). The mapping is from the PIC18 CANCON encoding; the replies are `C2 <mode> 00` on hardware.
const unsigned CAN_MODE_NORMAL = 0x01;
const unsigned CAN_MODE_CONFIGURATION = 0x02;
Bytes canModeCommand(unsigned mode);
// The eight 0x83 slots are not eight IDs. The firmware writes slot 1 and 2 to the CAN module's two receive masks
// (RXM0 at 0xF18, RXM1 at 0xF1C) and slots 3 to 8 to its six receive filters (RXF0 to RXF5 at 0xF00 to 0xF14);
// RXM0 covers RXF0 and RXF1, RXM1 covers RXF2 to RXF5. A frame passes when (ID xor filter) and mask is 0, so a
// mask of 0 passes everything. FW 1.70 in the MPLAB X simulator wrote exactly these registers, and the model
// reproduced the IDs that reached the host on a 1.99 cable (docs/opcom-protocol.md).
const unsigned FILTER_SLOTS = 8;
const unsigned FILTER_COUNT = 6;
const uint32_t FILTER_EXACT_MASK = 0x7FF;
// 82 02, the eight 0x83 slots, then 82 01: both masks 0x7FF, the IDs in the six filters (the first one repeated to fill
// them, never a stray 0), then normal mode. ids holds 1 to FILTER_COUNT 11-bit IDs.
std::vector<Bytes> hardwareFilterSequence(const std::vector<unsigned> &ids);
// The same sequence with both masks and all six filters 0: a mask of 0 compares no bits, so every ID passes. A known state
// instead of the adapter's power-on values, which are not known. It is only as safe as the bus is quiet (see the limit below).
std::vector<Bytes> acceptAllFilterSequence();
// What HS-CAN connects with when HwFilterIds is empty: the standard OBD-II response IDs 7E8 to 7ED, a few frames per second at
// most, so a connect cannot start the adapter receiving a whole busy bus.
std::vector<unsigned> defaultHighSpeedFilterIds();

// Hardware limit, measured 2026-12-11 on one cable (firmware 1.99, HS-CAN, running vehicle): about 300 received frames per
// second is the most the adapter handled without damage; 400 damaged its output, 500 and up locked it up until it was power
// cycled. The driver traces a warning above the first value. docs/opcom-protocol.md, "Hardware limit".
const unsigned RX_RATE_WARN_PER_SECOND = 250;
const unsigned RX_RATE_LIMIT_PER_SECOND = 300;
std::vector<Bytes> initSequence();
// Which bus the adapter is set to. HS-CAN, MS-CAN and single-wire CAN have been seen receiving steady traffic on a
// vehicle (docs/opcom-protocol.md, Bus setup). Their bit timing is still not proven (item C2).
enum Bus { BusHighSpeed, BusMediumSpeed, BusSingleWire };
// The command sequence that selects a bus and sends its 0x81 record. The record's bit-rate effect is not proven (item C2).
std::vector<Bytes> busSetup(Bus bus);
// The J2534 DATA_RATE of a bus: 500000, 95200 and 33333.
unsigned busDataRate(Bus bus);
const char *busName(Bus bus);

// A reply the driver accepts for a command.
struct Expect {
    unsigned char first;  // first payload byte
    bool optional;        // silence is accepted (82 01 and 82 03 in the simulator)
};
Expect expectationFor(const Bytes &command);

// Reply payload first byte for a command: 0x40 + command, except 0xAA and 0xAB.
unsigned char replyCode(unsigned char command);

// 0xAA reply to "major.minor", e.g. EA 01 70 -> "1.70". Empty when it is not a version report.
std::string parseVersion(const Bytes &reply);
// Compares "1.70" style strings numerically. Negative, zero or positive.
int compareVersion(const std::string &left, const std::string &right);

// A received frame, from a 0x91 payload. False when the payload is malformed.
struct RxFrame {
    uint32_t id;
    unsigned length;
    unsigned char data[8];
    uint32_t timestampUs;
};
bool decodeReceive(const Bytes &payload, IdByteOrder order, RxFrame &frame);

} // namespace opcom
