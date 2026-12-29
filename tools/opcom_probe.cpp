// SPDX-License-Identifier: GPL-3.0-only
// Read-only probe of an OP-COM adapter: opens the transport, listens, sends the 0xAA firmware
// version query (and, with --identity, the 0xAB identity query) and prints every byte it gets
// back. It never sends the driver's init sequence, a bus setup, a filter or a transmit command, so
// it does not change the adapter's CAN mode and puts nothing on a vehicle bus. The adapter's mode
// cannot be read back (docs/opcom-protocol.md), so nothing here depends on it.
#include "../opcom/protocol.h"
#include "../platform/platform.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

// --repeat prints one trace and then only the totals, so 50 queries stay readable.
static bool traceOff = false;

static void printHex(const char *label, const unsigned char *data, size_t size) {
    if (traceOff) {
        return;
    }
    printf("%s (%u bytes):", label, static_cast<unsigned>(size));
    for (size_t i = 0; i < size; ++i) {
        printf(" %02X", data[i]);
    }
    printf("\n");
}

// Reads whatever arrives for `duration` ms, feeds the parser and prints the raw bytes. Returns the
// number of bytes received.
static size_t collect(platform::Stream &stream, opcom::FrameParser &parser, uint32_t duration, const char *label) {
    unsigned char buffer[256];
    size_t total = 0;
    uint32_t deadline = platform::milliseconds() + duration;
    while (platform::timeLeft(deadline)) {
        size_t got = stream.readSome(buffer, sizeof(buffer), platform::timeLeft(deadline));
        if (got) {
            printHex(label, buffer, got);
            parser.feed(buffer, got);
            total += got;
        }
    }
    return total;
}

// --byte-gap (ms) or --byte-gap-us: the pause between the bytes of a frame, which go out one per
// write. 0 is separate writes with no pause. The default is the driver's ByteGapUs default.
static uint32_t byteGapUs = 500;

// What the last query saw, for the report when it gets no answer.
static size_t lastReceived = 0;
static std::string lastUnmatched;

// One query: the frame goes out, the reply is read for up to `wait` ms. True when a payload
// starting with `expected` arrived.
static bool query(platform::Stream &stream,
                  opcom::FrameParser &parser,
                  opcom::ChecksumMode mode,
                  unsigned char command,
                  unsigned char expected,
                  uint32_t wait,
                  opcom::Bytes &reply) {
    opcom::Bytes frame = opcom::encodeFrame(opcom::Bytes(1, command), mode);
    printHex("send", &frame[0], frame.size());
    // The same paced write the driver uses: one byte per write. The original OP-COM software does
    // this with 2 to 3 ms between bytes (capture); a burst gets a 7F error reply.
    stream.writePaced(&frame[0], frame.size(), byteGapUs, platform::milliseconds() + 500);
    lastReceived = collect(stream, parser, wait, "recv");
    lastUnmatched.clear();
    opcom::Bytes payload;
    while (parser.next(payload)) {
        printHex("payload", &payload[0], payload.size());
        if (!payload.empty() && payload[0] == expected) {
            reply = payload;
            return true;
        }
        // Kept for the miss report: an error reply such as 7F 7F xx is not a silent adapter.
        char text[8];
        for (size_t i = 0; i < payload.size() && lastUnmatched.size() < 60; ++i) {
            snprintf(text, sizeof(text), " %02X", payload[i]);
            lastUnmatched += text;
        }
        lastUnmatched += " |";
    }
    return false;
}

// The only commands the probe will send: queries, none of which sets a mode or touches a bus.
// 3E is what the original OP-COM software sends first (capture); AA and AB are the
// documented version and identity queries. Anything else is refused.
static bool isAllowedQuery(unsigned command) {
    return command == 0x3E || command == 0xAA || command == 0xAB;
}

static void usage() {
    printf("Usage: opcom-probe [--transport d2xx|winusb|com|tcp] [--serial FTDI-SERIAL] [--com NAME]\n"
           "                   [--host IPV4] [--port N] [--baud N] [--checksum length|payload]\n"
           "                   [--identity] [--command 3E|AA|AB [--repeat N]] [--byte-gap MS | --byte-gap-us US (0 to 5000, default 500)] [--wait MS]\n"
           "Sends only 0xAA (firmware version), and 0xAB with --identity. --command sends just that one\n"
           "query instead (3E, AA or AB; nothing else is accepted); --repeat sends it N times (1 to 1000) in the\n"
           "one open session and prints the totals. Default transport: d2xx. winusb needs a WINUSB=1 build and the\n"
           "cable bound to WinUSB.\n");
}

int main(int argc, char **argv) {
    std::string transport = "d2xx";
    std::string serial;
    std::string com = "COM3";
    std::string host = "127.0.0.1";
    unsigned port = 23200;
    unsigned baud = 500000;
    unsigned wait = 1000;
    bool identity = false;
    int single = -1; // --command: the one query to send, instead of AA (and AB)
    unsigned repeat = 1;
    opcom::ChecksumMode mode = opcom::ChecksumWithLength;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        bool hasValue = i + 1 < argc;
        if (arg == "--transport" && hasValue) {
            transport = argv[++i];
        } else if (arg == "--serial" && hasValue) {
            serial = argv[++i];
        } else if (arg == "--com" && hasValue) {
            com = argv[++i];
        } else if (arg == "--host" && hasValue) {
            host = argv[++i];
        } else if (arg == "--port" && hasValue) {
            port = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--baud" && hasValue) {
            baud = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--byte-gap" && hasValue) {
            int milliseconds = atoi(argv[++i]);
            if (milliseconds < 0 || milliseconds > 5) {
                usage();
                return 2;
            }
            byteGapUs = static_cast<uint32_t>(milliseconds) * 1000;
        } else if (arg == "--byte-gap-us" && hasValue) {
            int microseconds = atoi(argv[++i]);
            if (microseconds < 0 || microseconds > 5000) {
                usage();
                return 2;
            }
            byteGapUs = static_cast<uint32_t>(microseconds);
        } else if (arg == "--wait" && hasValue) {
            wait = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--checksum" && hasValue) {
            std::string value = argv[++i];
            if (value == "payload") {
                mode = opcom::ChecksumPayloadOnly;
            } else if (value != "length") {
                usage();
                return 2;
            }
        } else if (arg == "--command" && hasValue) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++i], &end, 16);
            if (!end || *end || !isAllowedQuery(static_cast<unsigned>(value))) {
                printf("refused: --command accepts only 3E, AA or AB\n");
                return 2;
            }
            single = static_cast<int>(value);
        } else if (arg == "--repeat" && hasValue) {
            int value = atoi(argv[++i]);
            if (value < 1 || value > 1000) {
                usage();
                return 2;
            }
            repeat = static_cast<unsigned>(value);
        } else if (arg == "--identity") {
            identity = true;
        } else {
            usage();
            return 2;
        }
    }
    if (transport != "d2xx" && transport != "winusb" && transport != "com" && transport != "tcp") {
        usage();
        return 2;
    }

    try {
        platform::Stream stream;
        if (transport == "d2xx") {
            stream.openD2xx(serial, baud);
        } else if (transport == "winusb") {
            stream.openWinUsb(serial, baud, platform::D2XX_DEFAULT_LATENCY_MS);
        } else if (transport == "com") {
            stream.openCom(com, baud);
        } else {
            stream.openTcp(host, port, 2000);
        }
        printf("opened %s transport at %u baud, checksum covers %s\n",
               transport.c_str(),
               baud,
               mode == opcom::ChecksumWithLength ? "length and payload" : "payload only");

        opcom::FrameParser parser;
        // Bytes before we send anything mean the adapter is already streaming (for example frames
        // from a live bus); they are reported, not hidden.
        size_t quiet = collect(stream, parser, 300, "unsolicited");
        printf("listen 300 ms: %u unsolicited byte(s)\n", static_cast<unsigned>(quiet));

        opcom::Bytes reply;
        int result = 0;
        if (single >= 0) {
            unsigned char command = static_cast<unsigned char>(single);
            unsigned answered = 0;
            opcom::Bytes first;
            for (unsigned n = 0; n < repeat; ++n) {
                // The first query is traced in full; the rest only count.
                traceOff = n > 0;
                if (query(stream, parser, mode, command, opcom::replyCode(command), wait, reply)) {
                    if (n == 0) {
                        first = reply;
                        printHex("reply payload", &reply[0], reply.size());
                    }
                    // A later reply that differs from the first is a failure, not a success.
                    if (reply == first) {
                        ++answered;
                    } else {
                        printf("query %u: reply differs from the first\n", n + 1);
                    }
                } else {
                    printf("query %u: no 0x%02X reply within %u ms (%u byte(s) received, other payloads:%s)\n",
                           n + 1,
                           command,
                           wait,
                           static_cast<unsigned>(lastReceived),
                           lastUnmatched.empty() ? " none" : lastUnmatched.c_str());
                }
            }
            traceOff = false;
            if (answered != repeat) {
                result = 1;
            }
            if (repeat > 1) {
                printf("answered %u of %u queries in one session\n", answered, repeat);
            }
            printf("bad checksums: %u, resyncs: %u\n", parser.badChecksums(), parser.desyncs());
            stream.close();
            return result;
        }
        if (query(stream, parser, mode, 0xAA, opcom::replyCode(0xAA), wait, reply)) {
            std::string version = opcom::parseVersion(reply);
            printf("firmware version: %s\n", version.empty() ? "(reply is not a version report)" : version.c_str());
        } else {
            printf("no firmware version reply within %u ms\n", wait);
            result = 1;
        }
        if (identity) {
            if (query(stream, parser, mode, 0xAB, opcom::replyCode(0xAB), wait, reply)) {
                std::string text(reply.begin() + 1, reply.end());
                printf("identity: %s\n", text.c_str());
            } else {
                printf("no identity reply within %u ms\n", wait);
                result = 1;
            }
        }
        printf("bad checksums: %u, resyncs: %u\n", parser.badChecksums(), parser.desyncs());
        stream.close();
        return result;
    } catch (const std::exception &error) {
        printf("probe failed: %s\n", error.what());
        return 3;
    }
}
