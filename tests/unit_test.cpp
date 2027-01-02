// SPDX-License-Identifier: GPL-3.0-only
// Host tests for the pure layers: OP-COM framing and commands, and the ISO 15765 machines. No
// adapter, port or clock is involved, so they say nothing about timing on a real cable.
#include "../driver/isotp.h"
#include "../opcom/protocol.h"
#include "../opcom/session.h"
#include "../platform/ftdi_usb.h"
#include "../platform/platform.h"
#include "../tools/opcom_ini.h"
#include <stdexcept>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                              \
    do {                                                                              \
        ++checks;                                                                     \
        if (!(condition)) {                                                           \
            ++failures;                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);               \
        }                                                                             \
    } while (0)

using opcom::Bytes;

static Bytes bytes(const char *hex) {
    Bytes out;
    unsigned value;
    int used;
    while (sscanf(hex, " %2x%n", &value, &used) == 1) {
        out.push_back(static_cast<unsigned char>(value));
        hex += used;
    }
    return out;
}

static void testFraming() {
    // 74 -> 01 00 74 75 (docs/opcom-protocol.md).
    CHECK(opcom::encodeFrame(bytes("74"), opcom::ChecksumWithLength) == bytes("01 00 74 75"));
    CHECK(opcom::encodeFrame(bytes("AB"), opcom::ChecksumWithLength) == bytes("01 00 AB AC"));
    // An earlier reading of the PC application (00 00 length, payload-only sum). The cable does not speak it (C9).
    CHECK(opcom::encodeFrame(bytes("74"), opcom::ChecksumPayloadOnly) == bytes("00 00 74 74"));

    opcom::FrameParser parser;
    Bytes payload;
    Bytes reply = bytes("03 00 B4 75 00 2C");
    parser.feed(&reply[0], 2);
    CHECK(!parser.next(payload));
    parser.feed(&reply[2], reply.size() - 2);
    CHECK(parser.next(payload) && payload == bytes("B4 75 00"));
    CHECK(!parser.next(payload));

    // Two frames in one read.
    Bytes both = bytes("03 00 60 03 00 66 03 00 7F 7F 7F 80");
    parser.feed(&both[0], both.size());
    CHECK(parser.next(payload) && payload == bytes("60 03 00"));
    CHECK(parser.next(payload) && payload == bytes("7F 7F 7F"));

    // A corrupt byte ahead of a good frame: the parser drops bytes until it finds one again.
    Bytes damaged = bytes("FF 03 00 B4 75 00 2C");
    parser.feed(&damaged[0], damaged.size());
    CHECK(parser.next(payload) && payload == bytes("B4 75 00"));
    CHECK(parser.desyncs() > 0);

    // A bad checksum is counted and skipped.
    opcom::FrameParser strict;
    Bytes bad = bytes("03 00 B4 75 00 2D 03 00 B4 75 00 2C");
    strict.feed(&bad[0], bad.size());
    CHECK(strict.next(payload) && payload == bytes("B4 75 00"));
    CHECK(strict.badChecksums() == 1);
}

static void testCommands() {
    CHECK(opcom::replyCode(0x74) == 0xB4);
    CHECK(opcom::replyCode(0xAA) == 0xEA);
    CHECK(opcom::replyCode(0xAB) == 0xEB);
    CHECK(opcom::replyCode(0x90) == 0xD0);
    CHECK(opcom::expectationFor(bytes("82 01")).optional);
    CHECK(opcom::expectationFor(bytes("82 03")).optional);
    CHECK(!opcom::expectationFor(bytes("82 02")).optional);
    CHECK(opcom::canModeCommand(opcom::CAN_MODE_NORMAL) == bytes("82 01"));
    {
        // Masks first (slots 1 and 2), then the six filters, the first ID filling the unused ones.
        std::vector<unsigned> ids;
        ids.push_back(0x300);
        ids.push_back(0x301);
        std::vector<opcom::Bytes> filter = opcom::hardwareFilterSequence(ids);
        CHECK(filter.size() == 10);
        CHECK(filter[0] == bytes("82 02"));
        CHECK(filter[1] == bytes("83 01 FF 07 00 00"));
        CHECK(filter[2] == bytes("83 02 FF 07 00 00"));
        CHECK(filter[3] == bytes("83 03 00 03 00 00"));
        CHECK(filter[4] == bytes("83 04 01 03 00 00"));
        CHECK(filter[5] == bytes("83 05 00 03 00 00"));
        CHECK(filter[8] == bytes("83 08 00 03 00 00"));
        CHECK(filter[9] == bytes("82 01"));
    }
    {
        // Both masks and every filter 0 passes everything; the HS-CAN initial filter is the OBD-II response IDs.
        std::vector<opcom::Bytes> all = opcom::acceptAllFilterSequence();
        CHECK(all.size() == 10);
        CHECK(all[0] == bytes("82 02"));
        CHECK(all[1] == bytes("83 01 00 00 00 00"));
        CHECK(all[8] == bytes("83 08 00 00 00 00"));
        CHECK(all[9] == bytes("82 01"));
        std::vector<unsigned> initial = opcom::defaultHighSpeedFilterIds();
        CHECK(initial.size() == opcom::FILTER_COUNT && initial[0] == 0x7E8 && initial[5] == 0x7ED);
    }
    CHECK(opcom::canModeCommand(opcom::CAN_MODE_CONFIGURATION) == bytes("82 02"));
    CHECK(!opcom::expectationFor(bytes("20 22")).optional);

    unsigned char data[] = {0x02, 0x3E};
    CHECK(opcom::transmitCommand(0x7DF, data, 2) == bytes("90 DF 07 00 00 02 02 3E"));
    CHECK(opcom::filterSlotCommand(1, 0x7DF) == bytes("83 01 DF 07 00 00"));
    CHECK(opcom::initSequence().size() == 9);
    CHECK(opcom::busSetup(opcom::BusHighSpeed) == std::vector<Bytes>({bytes("20 22"), bytes("20 23"), bytes("8E 01"), bytes("81 02")}));
    CHECK(opcom::busSetup(opcom::BusMediumSpeed) == std::vector<Bytes>({bytes("20 22"), bytes("20 24"), bytes("8E 01"), bytes("81 08 02 35 01 01 01")}));
    CHECK(opcom::busSetup(opcom::BusSingleWire) == std::vector<Bytes>({bytes("20 21"), bytes("84 03"), bytes("81 08 04 3C 03 03 03")}));
    CHECK(opcom::busDataRate(opcom::BusHighSpeed) == 500000 && opcom::busDataRate(opcom::BusMediumSpeed) == 95200 &&
          opcom::busDataRate(opcom::BusSingleWire) == 33333);
    CHECK(std::string(opcom::busName(opcom::BusMediumSpeed)) == "MS-CAN");

    CHECK(opcom::parseVersion(bytes("EA 01 70")) == "1.70");
    CHECK(opcom::parseVersion(bytes("EA 01 59")) == "1.59");
    CHECK(opcom::parseVersion(bytes("EA 01 7A")).empty());
    CHECK(opcom::parseVersion(bytes("EB 01 70")).empty());
    CHECK(opcom::compareVersion("1.70", "1.59") > 0);
    CHECK(opcom::compareVersion("1.59", "1.70") < 0);
    CHECK(opcom::compareVersion("1.7", "1.07") == 0);
    CHECK(opcom::compareVersion("2.00", "1.99") > 0);

    opcom::RxFrame frame;
    CHECK(opcom::decodeReceive(bytes("91 00 00 07 E8 04 03 7E 05 00"), opcom::IdBigEndian, frame));
    CHECK(frame.id == 0x7E8 && frame.length == 4 && frame.data[1] == 0x7E);
    // The same bytes read little endian give a different (and here out of range) ID.
    CHECK(opcom::decodeReceive(bytes("91 E8 07 00 00 04 03 7E 05 00"), opcom::IdLittleEndian, frame));
    CHECK(frame.id == 0x7E8);
    CHECK(!opcom::decodeReceive(bytes("91 00 00 07 E8 09 00"), opcom::IdBigEndian, frame));
    CHECK(!opcom::decodeReceive(bytes("91 00 00 07 E8 04 03"), opcom::IdBigEndian, frame));
}

static std::vector<unsigned char> seq(unsigned count) {
    std::vector<unsigned char> out;
    for (unsigned i = 0; i < count; ++i) {
        out.push_back(static_cast<unsigned char>(i));
    }
    return out;
}

static isotp::Frame flow(unsigned status, unsigned block, unsigned st) {
    isotp::Frame f;
    f.data[0] = static_cast<unsigned char>(0x30 | status);
    f.data[1] = static_cast<unsigned char>(block);
    f.data[2] = static_cast<unsigned char>(st);
    f.length = 3;
    return f;
}

static void testSingleFrameTransmit() {
    isotp::Transmitter tx;
    isotp::Addressing address;
    isotp::Params params;
    params.padValue = 0xAA;
    CHECK(tx.begin(address, params, seq(3), false, 0));
    isotp::Frame frame;
    CHECK(tx.frameDue(0) && tx.nextFrame(frame, 0));
    CHECK(frame.length == 4 && frame.data[0] == 0x03 && frame.data[3] == 0x02);
    tx.frameSent(true, 1);
    CHECK(tx.state() == isotp::Transmitter::Done);

    // Padding fills to eight bytes.
    CHECK(tx.begin(address, params, seq(3), true, 0));
    CHECK(tx.nextFrame(frame, 0));
    CHECK(frame.length == 8 && frame.data[4] == 0xAA && frame.data[7] == 0xAA);

    CHECK(!tx.begin(address, params, std::vector<unsigned char>(), false, 0));
    CHECK(!tx.begin(address, params, seq(4096 > 4095 ? 4096 : 0), false, 0));
    // Seven bytes is the longest single frame; eight needs a first frame.
    CHECK(tx.begin(address, params, seq(7), false, 0) && tx.nextFrame(frame, 0) && frame.data[0] == 0x07);
    CHECK(tx.begin(address, params, seq(8), false, 0) && tx.nextFrame(frame, 0) && frame.data[0] == 0x10);
}

static void testMultiFrameTransmit() {
    isotp::Transmitter tx;
    isotp::Addressing address;
    isotp::Params params;
    CHECK(tx.begin(address, params, seq(20), false, 100));
    isotp::Frame frame;
    CHECK(tx.nextFrame(frame, 100));
    CHECK(frame.length == 8 && frame.data[0] == 0x10 && frame.data[1] == 20 && frame.data[2] == 0);
    CHECK(!tx.frameDue(100));
    tx.frameSent(true, 101);
    CHECK(tx.state() == isotp::Transmitter::WaitFlowControl);
    CHECK(!tx.frameDue(101));
    // Clear to send, no block limit, 5 ms separation.
    CHECK(tx.onFlowControl(flow(0, 0, 5), 102));
    CHECK(tx.frameDue(102));
    CHECK(tx.nextFrame(frame, 102));
    CHECK(frame.data[0] == 0x21 && frame.data[1] == 6 && frame.length == 8);
    tx.frameSent(true, 103);
    CHECK(!tx.frameDue(107));  // 103 + 5 = 108
    CHECK(tx.frameDue(108));
    CHECK(tx.nextFrame(frame, 108));
    CHECK(frame.data[0] == 0x22 && frame.length == 8 - 0);
    tx.frameSent(true, 109);
    // 20 bytes: 6 in the first frame, then 7 and 7. The second consecutive frame ends the message.
    CHECK(tx.state() == isotp::Transmitter::Done);
    CHECK(!tx.frameDue(114));
}

static void testTransmitBlocksAndFailures() {
    isotp::Addressing address;
    isotp::Params params;
    isotp::Frame frame;
    // Block size 1: flow control is awaited after every consecutive frame.
    isotp::Transmitter tx;
    CHECK(tx.begin(address, params, seq(30), false, 0));
    CHECK(tx.nextFrame(frame, 0));
    tx.frameSent(true, 0);
    CHECK(tx.onFlowControl(flow(0, 1, 0), 1));
    CHECK(tx.nextFrame(frame, 1));
    tx.frameSent(true, 2);
    CHECK(tx.state() == isotp::Transmitter::WaitFlowControl);
    CHECK(tx.onFlowControl(flow(0, 1, 0), 3));
    CHECK(tx.nextFrame(frame, 3) && frame.data[0] == 0x22);

    // A flow control frame is not consumed by a transmitter that is not sending.
    isotp::Transmitter idle;
    CHECK(!idle.onFlowControl(flow(0, 0, 0), 4));

    // BS_TX and STMIN_TX override the receiver's values.
    isotp::Params forced;
    forced.blockSizeTx = 0;
    forced.stMinTx = 2;
    isotp::Transmitter override_;
    CHECK(override_.begin(address, forced, seq(30), false, 0));
    CHECK(override_.nextFrame(frame, 0));
    override_.frameSent(true, 0);
    CHECK(override_.onFlowControl(flow(0, 1, 50), 1));
    CHECK(override_.nextFrame(frame, 1));
    override_.frameSent(true, 1);
    CHECK(!override_.frameDue(2) && override_.frameDue(3));

    // Timeout waiting for flow control.
    isotp::Transmitter timeout;
    CHECK(timeout.begin(address, params, seq(30), false, 0));
    CHECK(timeout.nextFrame(frame, 0));
    timeout.frameSent(true, 0);
    timeout.poll(999);
    CHECK(timeout.state() == isotp::Transmitter::WaitFlowControl);
    timeout.poll(1000);
    CHECK(timeout.state() == isotp::Transmitter::Failed);

    // Overflow status fails the message.
    isotp::Transmitter overflow;
    CHECK(overflow.begin(address, params, seq(30), false, 0));
    CHECK(overflow.nextFrame(frame, 0));
    overflow.frameSent(true, 0);
    CHECK(overflow.onFlowControl(flow(2, 0, 0), 1));
    CHECK(overflow.state() == isotp::Transmitter::Failed);

    // WAIT frames: none tolerated by default, then a limit.
    isotp::Transmitter wait;
    CHECK(wait.begin(address, params, seq(30), false, 0));
    CHECK(wait.nextFrame(frame, 0));
    wait.frameSent(true, 0);
    CHECK(wait.onFlowControl(flow(1, 0, 0), 1));
    CHECK(wait.state() == isotp::Transmitter::Failed);
    isotp::Params patient;
    patient.waitLimit = 2;
    isotp::Transmitter waiter;
    CHECK(waiter.begin(address, patient, seq(30), false, 0));
    CHECK(waiter.nextFrame(frame, 0));
    waiter.frameSent(true, 0);
    CHECK(waiter.onFlowControl(flow(1, 0, 0), 1));
    CHECK(waiter.onFlowControl(flow(1, 0, 0), 2));
    CHECK(waiter.state() == isotp::Transmitter::WaitFlowControl);
    CHECK(waiter.onFlowControl(flow(1, 0, 0), 3));
    CHECK(waiter.state() == isotp::Transmitter::Failed);

    // A frame the adapter did not take fails the message.
    isotp::Transmitter lost;
    CHECK(lost.begin(address, params, seq(3), false, 0));
    CHECK(lost.nextFrame(frame, 0));
    lost.frameSent(false, 0);
    CHECK(lost.state() == isotp::Transmitter::Failed);
}

static void testEarlyFlowControl() {
    // The reader thread can see the receiver's flow control before the adapter's acknowledgement
    // of the frame it answers has been handled. It must not be lost.
    isotp::Addressing address;
    isotp::Params params;
    isotp::Frame frame;
    isotp::Transmitter tx;
    CHECK(tx.begin(address, params, seq(30), false, 0));
    CHECK(tx.nextFrame(frame, 0));
    CHECK(tx.state() == isotp::Transmitter::AwaitingAck);
    CHECK(tx.onFlowControl(flow(0, 2, 0), 1));
    tx.frameSent(true, 2);
    CHECK(tx.state() == isotp::Transmitter::WaitSeparation);
    CHECK(tx.nextFrame(frame, 2) && frame.data[0] == 0x21);
    tx.frameSent(true, 3);
    CHECK(tx.nextFrame(frame, 3) && frame.data[0] == 0x22);
    // The last frame of the block: flow control again arrives ahead of the acknowledgement.
    CHECK(tx.onFlowControl(flow(0, 2, 0), 4));
    tx.frameSent(true, 5);
    CHECK(tx.state() == isotp::Transmitter::WaitSeparation);

    // A flow control frame at any other time while sending is not taken.
    isotp::Transmitter single;
    CHECK(single.begin(address, params, seq(3), false, 0));
    CHECK(single.nextFrame(frame, 0));
    CHECK(!single.onFlowControl(flow(0, 0, 0), 1));
}

static void testSeparationDecoding() {
    CHECK(isotp::separationMs(0) == 0);
    CHECK(isotp::separationMs(20) == 20);
    CHECK(isotp::separationMs(0x7F) == 127);
    CHECK(isotp::separationMs(0xF1) == 1);
    CHECK(isotp::separationMs(0xF9) == 1);
    CHECK(isotp::separationMs(0x80) == 127);
    CHECK(isotp::separationMs(0xFA) == 127);
    CHECK(isotp::expired(5, 5));
    CHECK(!isotp::expired(4, 5));
    CHECK(isotp::expired(2, 0xFFFFFFF0u));  // wraps
}

static isotp::Frame frameOf(const char *hex) {
    isotp::Frame f;
    Bytes b = bytes(hex);
    f.length = static_cast<unsigned>(b.size());
    memcpy(f.data, &b[0], b.size());
    return f;
}

static void testReceive() {
    isotp::Addressing address;
    isotp::Params params;
    params.blockSize = 2;
    params.stMin = 10;
    isotp::Receiver rx;
    isotp::ReceiveResult r;

    rx.onFrame(address, params, false, frameOf("03 41 0C 1A"), 0, r);
    CHECK(r.consumed && r.complete && r.message == bytes("41 0C 1A") && !r.sendFlowControl);

    // 20 bytes: first frame, two consecutive frames in a block of two, then a third.
    isotp::ReceiveResult first;
    rx.onFrame(address, params, false, frameOf("10 14 01 02 03 04 05 06"), 0, first);
    CHECK(first.consumed && first.startOfMessage && first.sendFlowControl && !first.complete);
    CHECK(first.flowControl.length == 3 && first.flowControl.data[0] == 0x30 &&
          first.flowControl.data[1] == 2 && first.flowControl.data[2] == 10);
    isotp::ReceiveResult c1;
    rx.onFrame(address, params, false, frameOf("21 07 08 09 0A 0B 0C 0D"), 1, c1);
    CHECK(c1.consumed && !c1.complete && !c1.sendFlowControl);
    isotp::ReceiveResult c2;
    rx.onFrame(address, params, false, frameOf("22 0E 0F 10 11 12 13 14"), 2, c2);
    CHECK(c2.consumed && c2.complete && c2.message.size() == 20 && c2.message[0] == 1 && c2.message[19] == 0x14);
    CHECK(!rx.receiving());

    // Block of two: a flow control after the second consecutive frame.
    isotp::Params block;
    block.blockSize = 2;
    isotp::Receiver blocks;
    isotp::ReceiveResult b0;
    blocks.onFrame(address, block, false, frameOf("10 1E 01 02 03 04 05 06"), 0, b0);
    isotp::ReceiveResult b1;
    blocks.onFrame(address, block, false, frameOf("21 07 08 09 0A 0B 0C 0D"), 1, b1);
    CHECK(!b1.sendFlowControl);
    isotp::ReceiveResult b2;
    blocks.onFrame(address, block, false, frameOf("22 0E 0F 10 11 12 13 14"), 2, b2);
    CHECK(b2.sendFlowControl && !b2.complete);

    // Sequence error drops the message.
    isotp::Receiver bad;
    isotp::ReceiveResult s0;
    bad.onFrame(address, params, false, frameOf("10 14 01 02 03 04 05 06"), 0, s0);
    isotp::ReceiveResult s1;
    bad.onFrame(address, params, false, frameOf("22 07 08 09 0A 0B 0C 0D"), 1, s1);
    CHECK(s1.consumed && s1.aborted && !bad.receiving());

    // A consecutive frame with nothing in progress is ignored.
    isotp::ReceiveResult stray;
    bad.onFrame(address, params, false, frameOf("21 07 08 09 0A 0B 0C 0D"), 1, stray);
    CHECK(!stray.consumed);

    // Timeout between frames.
    isotp::Receiver slow;
    isotp::ReceiveResult t0;
    slow.onFrame(address, params, false, frameOf("10 14 01 02 03 04 05 06"), 0, t0);
    CHECK(!slow.poll(999));
    CHECK(slow.poll(1000) && !slow.receiving());

    // Malformed single and first frames are ignored.
    isotp::Receiver odd;
    isotp::ReceiveResult o;
    odd.onFrame(address, params, false, frameOf("08 01 02 03 04 05 06 07"), 0, o);
    CHECK(!o.consumed);
    odd.onFrame(address, params, false, frameOf("00 01"), 0, o);
    CHECK(!o.consumed);
    odd.onFrame(address, params, false, frameOf("10 05 01 02 03 04 05 06"), 0, o);
    CHECK(!o.consumed);

    // Padded flow control.
    isotp::Params padded;
    padded.padValue = 0x55;
    isotp::Receiver padRx;
    isotp::ReceiveResult p;
    padRx.onFrame(address, padded, true, frameOf("10 14 01 02 03 04 05 06"), 0, p);
    CHECK(p.flowControl.length == 8 && p.flowControl.data[3] == 0x55);
}

static void testExtendedAddressing() {
    isotp::Addressing address;
    address.extended = true;
    address.localExtension = 0xF1;
    address.remoteExtension = 0x10;
    isotp::Params params;
    isotp::Transmitter tx;
    isotp::Frame frame;
    CHECK(tx.begin(address, params, seq(3), false, 0));
    CHECK(tx.nextFrame(frame, 0));
    CHECK(frame.length == 5 && frame.data[0] == 0x10 && frame.data[1] == 0x03);
    // Six bytes is the longest single frame with an address byte.
    CHECK(tx.begin(address, params, seq(6), false, 0) && tx.nextFrame(frame, 0) && frame.data[1] == 0x06);
    CHECK(tx.begin(address, params, seq(7), false, 0) && tx.nextFrame(frame, 0) && frame.data[1] == 0x10);
    CHECK(frame.data[0] == 0x10 && frame.data[2] == 7);

    isotp::Receiver rx;
    isotp::ReceiveResult r;
    rx.onFrame(address, params, false, frameOf("F1 02 41 0C"), 0, r);
    CHECK(r.consumed && r.complete && r.message == bytes("41 0C"));
    isotp::ReceiveResult other;
    rx.onFrame(address, params, false, frameOf("F2 02 41 0C"), 0, other);
    CHECK(!other.consumed);
}

static void testPacedWrite() {
    // One write per byte, in order, with a pause after every byte but the last.
    const unsigned char frame[] = {0x01, 0x00, 0xAA, 0xAB};
    std::vector<std::string> events;
    platform::writePacedWith(
        frame,
        sizeof(frame),
        500,
        [&](unsigned char byte) {
            char text[8];
            snprintf(text, sizeof(text), "w%02X", byte);
            events.push_back(text);
        },
        [&](uint32_t gap) { events.push_back(gap == 500 ? "p500" : "pBAD"); });
    const char *expected[] = {"w01", "p500", "w00", "p500", "wAA", "p500", "wAB"};
    CHECK(events.size() == 7);
    for (size_t i = 0; i < events.size() && i < 7; ++i) {
        CHECK(events[i] == expected[i]);
    }

    // A gap of 0 still splits the frame, with no pauses.
    events.clear();
    platform::writePacedWith(
        frame, sizeof(frame), 0, [&](unsigned char) { events.push_back("w"); }, [&](uint32_t) { events.push_back("p"); });
    CHECK(events.size() == 4);
    for (size_t i = 0; i < events.size(); ++i) {
        CHECK(events[i] == "w");
    }

    // A single byte and an empty frame have nothing to pause between.
    events.clear();
    platform::writePacedWith(frame, 1, 500, [&](unsigned char) { events.push_back("w"); }, [&](uint32_t) { events.push_back("p"); });
    platform::writePacedWith(frame, 0, 500, [&](unsigned char) { events.push_back("w"); }, [&](uint32_t) { events.push_back("p"); });
    CHECK(events.size() == 1 && events[0] == "w");

    // pauseMicros waits at least the time asked.
    uint32_t before = platform::microseconds();
    platform::pauseMicros(300);
    CHECK(static_cast<int32_t>(platform::microseconds() - before) >= 300);

    // The stream method has nothing to write for an empty frame, and reports a closed transport
    // for a real one instead of pausing past it.
    platform::Stream closed;
    const unsigned char one = 0x3E;
    closed.writePaced(&one, 0, 500, platform::milliseconds() + 100);
    bool threw = false;
    try {
        closed.writePaced(&one, 1, 500, platform::milliseconds() + 100);
    } catch (const std::exception &) {
        threw = true;
    }
    CHECK(threw);
}

// An adapter model in memory. A complete 0x90 frame is answered with the D0 acknowledgement (or the
// 7F 90 12 rejection) and then an ECU frame, both ready for the same read, which is how the reader
// thread can see a reply right behind the acknowledgement.
class MemoryPort : public opcom::Port {
  public:
    bool answer;
    bool reject;
    bool failWrite;
    int oddReply; // 1: only the 7F 7F 7F bad frame report, 4: the same as 7F 7F 00, 2: only a reply nothing waits for, 3: a bus frame with DLC 9
    MemoryPort()
        : answer(true), reject(false), failWrite(false), oddReply(0) {
    }
    size_t read(unsigned char *data, size_t max, uint32_t timeoutMs) {
        {
            platform::MutexLock lock(lock_);
            if (!out_.empty()) {
                size_t count = out_.size() < max ? out_.size() : max;
                memcpy(data, &out_[0], count);
                out_.erase(out_.begin(), out_.begin() + count);
                return count;
            }
        }
        platform::sleepMs(timeoutMs < 2 ? timeoutMs : 2);
        return 0;
    }
    void write(const unsigned char *data, size_t size) {
        if (failWrite) {
            throw std::runtime_error("cable removed");
        }
        platform::MutexLock lock(lock_);
        in_.insert(in_.end(), data, data + size);
        if (in_.size() < 2 || in_.size() < static_cast<size_t>(in_[0] | (in_[1] << 8)) + 3 || !answer) {
            return;
        }
        in_.clear();
        if (oddReply) {
            opcom::Bytes odd = opcom::encodeFrame(bytes(oddReply == 1 ? "7F 7F 7F" : oddReply == 2 ? "D1 00 00" : oddReply == 3 ? "91 00 00 07 E8 09 00" : "7F 7F 00"),
                                                  opcom::ChecksumWithLength);
            out_.insert(out_.end(), odd.begin(), odd.end());
            return;
        }
        opcom::Bytes ack;
        if (reject) {
            ack = bytes("7F 90 12");
        } else {
            ack = bytes("D0 00 00");
        }
        opcom::Bytes first = opcom::encodeFrame(ack, opcom::ChecksumWithLength);
        opcom::Bytes second = opcom::encodeFrame(bytes("91 00 00 07 E8 02 7E 00"), opcom::ChecksumWithLength);
        out_.insert(out_.end(), first.begin(), first.end());
        out_.insert(out_.end(), second.begin(), second.end());
    }
    bool alive() {
        return true;
    }
    void close() {
    }
    // Bus frames the adapter sends on its own: count frames of ID 0x7E8, one data byte each.
    void pushBusFrames(unsigned count) {
        platform::MutexLock lock(lock_);
        for (unsigned i = 0; i < count; ++i) {
            opcom::Bytes payload = bytes("91 00 00 07 E8 01 00");
            payload[6] = static_cast<unsigned char>(i);
            opcom::Bytes frame = opcom::encodeFrame(payload, opcom::ChecksumWithLength);
            out_.insert(out_.end(), frame.begin(), frame.end());
        }
    }

  private:
    platform::Mutex lock_;
    opcom::Bytes in_;
    opcom::Bytes out_;
};

// Records the order in which the hook and the unsolicited frames reach their callers.
class OrderRecorder : public opcom::FrameSink, public opcom::Completion {
  public:
    std::vector<std::string> events;
    void onFrame(const opcom::RxFrame &) {
        platform::MutexLock lock(lock_);
        events.push_back("frame");
    }
    void onFault(const char *) {
    }
    void onReply(opcom::Result result) {
        platform::MutexLock lock(lock_);
        events.push_back(result == opcom::Ok ? "ok" : result == opcom::Rejected ? "rejected" : "other");
    }

  private:
    platform::Mutex lock_;
};

static void testCompletionRunsBeforeTheFrameBehindTheReply() {
    const unsigned char data[] = {0x02, 0x3E, 0x00};
    opcom::Options options;
    options.replyTimeoutMs = 200;
    for (int round = 0; round < 3; ++round) {
        MemoryPort port;
        OrderRecorder recorder;
        port.reject = round == 1;
        port.answer = round != 2;
        opcom::Session session(port, recorder, options);
        session.start();
        opcom::Result result = session.transmit(0x7E0, data, sizeof(data), &recorder);
        // Let a frame that is still queued behind the reply reach the sink before looking.
        platform::sleepMs(30);
        session.stop();
        if (round == 0) {
            // The hook has run when transmit returns, and it came first although the frame was read with it.
            CHECK(result == opcom::Ok);
            CHECK(recorder.events.size() == 2 && recorder.events[0] == "ok" && recorder.events[1] == "frame");
        } else if (round == 1) {
            CHECK(result == opcom::Rejected);
            CHECK(recorder.events.size() == 2 && recorder.events[0] == "rejected" && recorder.events[1] == "frame");
        } else {
            // No reply: the caller completes the frame itself, so the hook never runs.
            CHECK(result == opcom::Silent);
            CHECK(recorder.events.empty());
        }
    }
}

// Paths a cable can take that the reply tests above do not: a failed write, a silent adapter followed by the
// late reply guard, the adapter's bad checksum report and a reply nothing is waiting for.
static void testSessionFailures() {
    opcom::Options options;
    options.replyTimeoutMs = 40;
    const opcom::Bytes version = bytes("AA");
    {
        MemoryPort port;
        OrderRecorder recorder;
        port.failWrite = true;
        opcom::Session session(port, recorder, options);
        session.start();
        CHECK(session.exec(version) == opcom::Failed);
        // A failed session stays failed.
        port.failWrite = false;
        CHECK(session.exec(version) == opcom::Failed);
        session.stop();
    }
    {
        MemoryPort port;
        OrderRecorder recorder;
        port.answer = false;
        opcom::Session session(port, recorder, options);
        session.start();
        CHECK(session.exec(version) == opcom::Silent);
        // The next command waits out the guard against a late reply, then runs and is silent again.
        uint32_t before = platform::milliseconds();
        CHECK(session.exec(version) == opcom::Silent);
        CHECK(platform::milliseconds() - before >= options.replyTimeoutMs);
        session.stop();
    }
    for (int kind = 1; kind <= 4; ++kind) {
        MemoryPort port;
        OrderRecorder recorder;
        port.oddReply = kind;
        opcom::Session session(port, recorder, options);
        session.start();
        CHECK(session.exec(version) == opcom::Silent);
        session.stop();
        CHECK(session.badChecksumReports() == (kind == 1 || kind == 4 ? 1u : 0u));
        CHECK(session.strayReplies() == (kind == 2 ? 1u : 0u));
        CHECK(session.undecodableFrames() == (kind == 3 ? 1u : 0u));
        CHECK(session.framesReceived() == 0);
    }
}

// The receive-rate warning and the stall signal the engine's watchdog uses.
static void testReceiveRate() {
    opcom::Options options;
    {
        MemoryPort port;
        OrderRecorder recorder;
        opcom::Session session(port, recorder, options);
        session.start();
        port.pushBusFrames(300);
        platform::sleepMs(150);
        // 300 frames inside one second is past RX_RATE_WARN_PER_SECOND: one warning for the window, and a peak that shows it.
        CHECK(session.framesReceived() == 300);
        CHECK(session.rateWarnings() == 1);
        CHECK(session.peakFramesPerSecond() >= opcom::RX_RATE_WARN_PER_SECOND);
        // Fast frames that stop for two seconds look like a lock-up (the caller asks the adapter before believing it) ...
        CHECK(!session.looksStalled(platform::milliseconds()));
        CHECK(session.looksStalled(platform::milliseconds() + 3000));
        // ... until the adapter has answered, which clears the suspicion.
        session.clearStallSuspicion();
        CHECK(!session.looksStalled(platform::milliseconds() + 3000));
        session.stop();
    }
    {
        // A slow bus never warns and never looks stalled.
        MemoryPort port;
        OrderRecorder recorder;
        opcom::Session session(port, recorder, options);
        session.start();
        port.pushBusFrames(20);
        platform::sleepMs(100);
        CHECK(session.framesReceived() == 20);
        CHECK(session.rateWarnings() == 0);
        CHECK(!session.looksStalled(platform::milliseconds() + 3000));
        session.stop();
    }
    {
        // No frames at all is not a stall either: nothing was arriving fast.
        MemoryPort port;
        OrderRecorder recorder;
        opcom::Session session(port, recorder, options);
        session.start();
        platform::sleepMs(30);
        CHECK(!session.looksStalled(platform::milliseconds() + 10000));
        session.stop();
    }
}

// A UsbDevice that records the requests and answers bulk-in from a script.
class FakeUsb : public platform::UsbDevice {
  public:
    struct Request {
        uint8_t request;
        uint16_t value;
        uint16_t index;
    };
    std::vector<Request> requests;
    std::vector<Bytes> packets;
    Bytes sent;
    bool failIn;
    bool failOut;
    size_t next;

    FakeUsb() : failIn(false), failOut(false), next(0) {}
    void vendorOut(uint8_t request, uint16_t value, uint16_t index, uint32_t) override {
        Request entry = {request, value, index};
        requests.push_back(entry);
    }
    size_t bulkIn(unsigned char *data, size_t size, uint32_t) override {
        if (failIn) {
            throw std::runtime_error("unplugged");
        }
        if (next >= packets.size()) {
            return 0;
        }
        const Bytes &packet = packets[next++];
        size_t count = packet.size() < size ? packet.size() : size;
        memcpy(data, packet.data(), count);
        return count;
    }
    void bulkOut(const unsigned char *data, size_t size, uint32_t) override {
        if (failOut) {
            throw std::runtime_error("write failed");
        }
        sent.insert(sent.end(), data, data + size);
    }
};

static bool isRequest(const FakeUsb::Request &entry, uint8_t request, uint16_t value, uint16_t index) {
    return entry.request == request && entry.value == value && entry.index == index;
}

// The FT232R protocol over WinUSB's transfers: the setup sequence, the status bytes, and the writes.
static void testFtdiCable() {
    FakeUsb *usb = new FakeUsb();
    platform::FtdiCable cable(usb, 500000, 2);
    // Baud divisor 6 (3 MHz base for 500000), 8N1, no flow control, latency 2 ms, DTR and RTS, then both purges.
    CHECK(usb->requests.size() == 8);
    if (usb->requests.size() == 8) {
        CHECK(isRequest(usb->requests[0], 0x03, 6, 0));
        CHECK(isRequest(usb->requests[1], 0x04, 8, 0));
        CHECK(isRequest(usb->requests[2], 0x02, 0, 0));
        CHECK(isRequest(usb->requests[3], 0x09, 2, 0));
        CHECK(isRequest(usb->requests[4], 0x01, 0x0101, 0));
        CHECK(isRequest(usb->requests[5], 0x01, 0x0202, 0));
        CHECK(isRequest(usb->requests[6], 0x00, 1, 0));
        CHECK(isRequest(usb->requests[7], 0x00, 2, 0));
    }

    // Each bulk-in packet starts with two status bytes. A status-only packet is skipped; a packet with more
    // payload than the caller asked for keeps the rest for the next read.
    usb->packets.push_back(bytes("01 60 61 62"));
    usb->packets.push_back(bytes("01 60"));
    usb->packets.push_back(bytes("01 60 63 64 65"));
    unsigned char buffer[16] = {};
    CHECK(cable.read(buffer, sizeof(buffer), 100) == 2);
    CHECK(memcmp(buffer, "ab", 2) == 0);
    CHECK(cable.read(buffer, 1, 100) == 1);
    CHECK(buffer[0] == 'c');
    CHECK(cable.read(buffer, sizeof(buffer), 100) == 2);
    CHECK(memcmp(buffer, "de", 2) == 0);
    CHECK(cable.read(buffer, sizeof(buffer), 20) == 0);
    CHECK(cable.alive());

    // alive() makes no transfer: a packet waiting on the device is still there after it.
    usb->packets.push_back(bytes("01 60 66"));
    size_t consumed = usb->next;
    CHECK(cable.alive());
    CHECK(usb->next == consumed);
    CHECK(cable.read(buffer, sizeof(buffer), 100) == 1);
    CHECK(buffer[0] == 'f');

    // close() clears DTR and RTS and purges both buffers. A second call adds nothing.
    size_t beforeClose = usb->requests.size();
    cable.close();
    CHECK(usb->requests.size() == beforeClose + 4);
    if (usb->requests.size() == beforeClose + 4) {
        CHECK(isRequest(usb->requests[beforeClose], 0x01, 0x0100, 0));
        CHECK(isRequest(usb->requests[beforeClose + 1], 0x01, 0x0200, 0));
        CHECK(isRequest(usb->requests[beforeClose + 2], 0x00, 1, 0));
        CHECK(isRequest(usb->requests[beforeClose + 3], 0x00, 2, 0));
    }
    cable.close();
    CHECK(usb->requests.size() == beforeClose + 4);

    // Writes go out in one transfer each, as the caller paces them.
    const unsigned char out[3] = {'x', 'y', 'z'};
    cable.write(out, sizeof(out), 100);
    CHECK(usb->sent.size() == 3 && memcmp(&usb->sent[0], out, 3) == 0);
    usb->failOut = true;
    bool writeFailed = false;
    try {
        cable.write(out, 1, 100);
    } catch (const std::runtime_error &) {
        writeFailed = true;
    }
    CHECK(writeFailed);

    // A cable that has failed sends nothing on close: the device no longer answers.
    FakeUsb *dead = new FakeUsb();
    platform::FtdiCable deadCable(dead, 500000, 2);
    dead->failOut = true;
    bool deadWrite = false;
    try {
        deadCable.write(out, 1, 100);
    } catch (const std::runtime_error &) {
        deadWrite = true;
    }
    CHECK(deadWrite);
    size_t deadBefore = dead->requests.size();
    deadCable.close();
    CHECK(dead->requests.size() == deadBefore);

    // A device that fails is not alive. The read that finds the failure marks it.
    usb->failIn = true;
    bool readFailed = false;
    try {
        cable.read(buffer, sizeof(buffer), 20);
    } catch (const std::runtime_error &) {
        readFailed = true;
    }
    CHECK(readFailed);
    CHECK(!cable.alive());

    // 460800 has no exact divisor from 3 MHz, so the setup is refused before any request.
    bool refused = false;
    try {
        platform::FtdiCable bad(new FakeUsb(), 460800, 2);
    } catch (const std::runtime_error &) {
        refused = true;
    }
    CHECK(refused);
}

// The configuration tool reads and writes one key of opcom.ini and must leave the rest of the file alone.
static void testIniText() {
    const std::string text = "; comment\n[device]\nTransport=com\nCOM=COM4\r\n\n[opcom]\nAllowTransmit=0\n";
    CHECK(iniValue(text, "device", "Transport", "x") == "com");
    CHECK(iniValue(text, "device", "COM", "x") == "COM4");
    CHECK(iniValue(text, "opcom", "Transport", "fallback") == "fallback");
    CHECK(iniValue(text, "device", "Missing", "fallback") == "fallback");
    CHECK(iniValue("[device]\nTransport=\n", "device", "Transport", "winusb") == "winusb");
    CHECK(iniValue("[a]\nKey=1\n[device]\nKey=2\n", "device", "Key", "") == "2");

    CHECK(setIniValue(text, "device", "Transport", "winusb") ==
          "; comment\n[device]\nTransport=winusb\nCOM=COM4\r\n\n[opcom]\nAllowTransmit=0\n");
    CHECK(setIniValue(text, "device", "D2xxSerial", "FT1") ==
          "; comment\n[device]\nTransport=com\nCOM=COM4\r\nD2xxSerial=FT1\r\n\n[opcom]\nAllowTransmit=0\n");
    CHECK(setIniValue("[opcom]\nAllowTransmit=0\n", "device", "Transport", "winusb") ==
          "[opcom]\nAllowTransmit=0\n\n[device]\nTransport=winusb\n");
    CHECK(setIniValue("", "device", "Transport", "winusb") == "[device]\nTransport=winusb\n");
    CHECK(setIniValue("[device]\nName=x", "device", "Transport", "winusb") == "[device]\nName=x\nTransport=winusb");
    CHECK(setIniValue("[a]\nKey=1\n[device]\n", "device", "Key", "2") == "[a]\nKey=1\n[device]\nKey=2\n");
}

int main() {
    testIniText();
    testFraming();
    testReceiveRate();
    testSessionFailures();
    testPacedWrite();
    testCompletionRunsBeforeTheFrameBehindTheReply();
    testCommands();
    testSingleFrameTransmit();
    testMultiFrameTransmit();
    testTransmitBlocksAndFailures();
    testEarlyFlowControl();
    testSeparationDecoding();
    testReceive();
    testExtendedAddressing();
    testFtdiCable();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
