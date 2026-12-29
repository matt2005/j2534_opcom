// SPDX-License-Identifier: GPL-3.0-only
// Bench tool: puts the OP-COM adapter's CAN module in loopback mode (82 03), sends frames and shows which ones come
// back through the receive filters. In loopback mode a transmitted frame goes to the module's own receiver and
// (PIC18 CAN convention, not verified on this adapter) not onto the bus, so no vehicle is needed and none must be
// attached. The tool sends 90 frames ONLY after the adapter has answered 82 03 with C2 03 00 and still answers AA.
// It reuses the driver's session, init sequence, bus setup and filter sequence. Not part of `all` or the packages.
#include "../opcom/protocol.h"
#include "../opcom/session.h"
#include "../platform/platform.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <string>
#include <vector>

namespace {

struct Received {
    opcom::RxFrame frame;
    uint32_t atMs;
};

class Collector : public opcom::FrameSink {
  public:
    std::vector<Received> frames;
    std::string fault;
    void onFrame(const opcom::RxFrame &frame) {
        platform::MutexLock lock(lock_);
        Received item;
        item.frame = frame;
        item.atMs = platform::milliseconds();
        frames.push_back(item);
    }
    void onFault(const char *reason) {
        platform::MutexLock lock(lock_);
        fault = reason;
    }
    std::vector<Received> take() {
        platform::MutexLock lock(lock_);
        std::vector<Received> out;
        out.swap(frames);
        return out;
    }

  private:
    platform::Mutex lock_;
};

const char *resultName(opcom::Result result) {
    switch (result) {
    case opcom::Ok:
        return "ok";
    case opcom::Silent:
        return "no reply";
    case opcom::Rejected:
        return "rejected (7F)";
    case opcom::Mismatch:
        return "unexpected reply";
    default:
        return "transport failed";
    }
}

std::string hex(const opcom::Bytes &data) {
    std::string text;
    char piece[4];
    for (size_t i = 0; i < data.size(); ++i) {
        snprintf(piece, sizeof(piece), "%02X ", data[i]);
        text += piece;
    }
    return text;
}

// One command through the session; prints the command and the answer.
opcom::Result send(opcom::Session &session, const opcom::Bytes &command, opcom::Bytes *reply = NULL) {
    opcom::Bytes local;
    opcom::Result result = session.exec(command, &local);
    printf("  %-28s -> %s", hex(command).c_str(), resultName(result));
    if (result == opcom::Ok || result == opcom::Rejected) {
        printf(": %s", hex(local).c_str());
    }
    printf("\n");
    if (reply) {
        *reply = local;
    }
    return result;
}

bool alive(opcom::Session &session, std::string &version) {
    opcom::Bytes reply;
    opcom::Bytes query(1, 0xAA);
    if (session.exec(query, &reply) != opcom::Ok) {
        return false;
    }
    version = opcom::parseVersion(reply);
    return true;
}

// The test pattern for one frame: data[0] the ID's low byte, data[1] the round (low 8 bits), then a fixed run.
void fill(unsigned char *data, unsigned dlc, unsigned id, unsigned round) {
    for (unsigned i = 0; i < dlc; ++i) {
        data[i] = i == 0 ? static_cast<unsigned char>(id & 0xFF)
                         : i == 1 ? static_cast<unsigned char>(round) : static_cast<unsigned char>(0xA0 + i);
    }
}

std::vector<unsigned> parseList(const char *text) {
    std::vector<unsigned> values;
    std::string item;
    for (const char *p = text;; ++p) {
        if (*p == ',' || *p == 0) {
            if (!item.empty()) {
                values.push_back(static_cast<unsigned>(strtoul(item.c_str(), NULL, 16)));
            }
            item.clear();
            if (!*p) {
                break;
            }
        } else {
            item += *p;
        }
    }
    return values;
}

} // namespace

int main(int argc, char **argv) {
    std::string serial;
    std::vector<unsigned> filter = parseList("123,456,7E0");
    std::vector<unsigned> test = parseList("123,456,7E0,124,555,000,7FF,0A3");
    unsigned repeat = 5;
    unsigned gapUs = 500;
    unsigned dlc = 2;
    unsigned pauseMs = 5;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--serial" && i + 1 < argc) {
            serial = argv[++i];
        } else if (arg == "--filter" && i + 1 < argc) {
            filter = parseList(argv[++i]);
        } else if (arg == "--test-ids" && i + 1 < argc) {
            test = parseList(argv[++i]);
        } else if (arg == "--repeat" && i + 1 < argc) {
            repeat = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--dlc" && i + 1 < argc) {
            dlc = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--pause-ms" && i + 1 < argc) {
            pauseMs = static_cast<unsigned>(atoi(argv[++i]));
        } else if (arg == "--byte-gap-us" && i + 1 < argc) {
            gapUs = static_cast<unsigned>(atoi(argv[++i]));
        } else {
            printf("Usage: opcom-loopback [--serial FTDI-SERIAL] [--filter ID,ID,.. (1 to 6, hex)] [--test-ids ID,.. (hex)]\n"
                   "                      [--repeat N] [--dlc 2 to 8] [--pause-ms MS] [--byte-gap-us US]\n"
                   "Bench only: HS-CAN setup, 82 02, both masks 7FF, the filters, then loopback (82 03). Frames are sent\n"
                   "only if 82 03 is answered C2 03 00 and AA still answers. Ends with 82 02.\n");
            return 2;
        }
    }
    if (filter.empty() || filter.size() > opcom::FILTER_COUNT || repeat == 0 || repeat > 1000 || dlc < 2 || dlc > 8) {
        printf("need 1 to %u filter IDs, --repeat 1 to 1000 and --dlc 2 to 8\n", opcom::FILTER_COUNT);
        return 2;
    }
    try {
        opcom::StreamPort port(500, gapUs);
        port.stream.openD2xx(serial, 500000);
        Collector collector;
        opcom::Options options;
        options.replyTimeoutMs = 500;
        opcom::Session session(port, collector, options);
        session.start();
        printf("opened; init sequence (as the driver sends it):\n");
        std::vector<opcom::Bytes> init = opcom::initSequence();
        for (size_t i = 0; i < init.size(); ++i) {
            if (send(session, init[i]) != opcom::Ok) {
                printf("init failed; stopping\n");
                session.stop();
                return 1;
            }
        }
        printf("HS-CAN setup:\n");
        std::vector<opcom::Bytes> bus = opcom::busSetup(opcom::BusHighSpeed);
        for (size_t i = 0; i < bus.size(); ++i) {
            if (send(session, bus[i]) != opcom::Ok) {
                printf("bus setup failed; stopping\n");
                session.stop();
                return 1;
            }
        }
        printf("filter (82 02, masks 7FF, filters), then loopback instead of normal mode:\n");
        std::vector<opcom::Bytes> sequence = opcom::hardwareFilterSequence(filter);
        sequence.pop_back(); // the trailing 82 01: this tool asks for loopback instead
        for (size_t i = 0; i < sequence.size(); ++i) {
            if (send(session, sequence[i]) != opcom::Ok) {
                printf("filter setup failed; stopping\n");
                session.stop();
                return 1;
            }
        }
        opcom::Bytes reply;
        opcom::Result mode = send(session, opcom::canModeCommand(3), &reply);
        std::string version;
        bool up = alive(session, version);
        printf("  AA after 82 03: %s\n", up ? ("answered, firmware " + version).c_str() : "NO REPLY");
        bool loopback = mode == opcom::Ok && reply.size() >= 2 && reply[0] == 0xC2 && reply[1] == 0x03;
        if (!loopback || !up) {
            printf("loopback not confirmed (82 03 must answer C2 03 00 and AA must answer): nothing was transmitted.\n");
            if (up) {
                send(session, opcom::canModeCommand(opcom::CAN_MODE_CONFIGURATION));
            }
            session.stop();
            return 1;
        }
        printf("loopback confirmed; sending %u frame(s) per ID, IDs:", repeat);
        for (size_t i = 0; i < test.size(); ++i) {
            printf(" %03X", test[i]);
        }
        printf("\n");
        collector.take();
        std::map<unsigned, unsigned> sent, acked;
        for (unsigned round = 0; round < repeat; ++round) {
            for (size_t i = 0; i < test.size(); ++i) {
                unsigned char data[8];
                fill(data, dlc, test[i], round);
                ++sent[test[i]];
                opcom::Result result = session.transmit(test[i], data, dlc);
                if (result == opcom::Ok) {
                    ++acked[test[i]];
                } else {
                    printf("  transmit %03X round %u: %s\n", test[i], round, resultName(result));
                }
                if (pauseMs) {
                    platform::sleepMs(pauseMs);
                }
            }
        }
        platform::sleepMs(300);
        std::vector<Received> got = collector.take();
        std::map<unsigned, unsigned> back, wrong, lastRound;
        unsigned outOfOrder = 0;
        for (size_t i = 0; i < got.size(); ++i) {
            const opcom::RxFrame &f = got[i].frame;
            unsigned char expected[8];
            fill(expected, dlc, f.id, f.data[1]);
            if (f.length != dlc || memcmp(expected, f.data, dlc) != 0) {
                ++wrong[f.id];
            }
            // The round is one byte: past 256 rounds only repeats are meaningful, so compare modulo 256 for rounds below that.
            if (repeat <= 256 && back[f.id] && f.data[1] <= lastRound[f.id]) {
                ++outOfOrder;
            }
            lastRound[f.id] = f.data[1];
            ++back[f.id];
        }
        bool inFilter[0x800];
        memset(inFilter, 0, sizeof(inFilter));
        for (size_t i = 0; i < filter.size(); ++i) {
            inFilter[filter[i] & 0x7FF] = true;
        }
        printf("\nID   in filter  sent  acked(D0)  received  data wrong\n");
        for (size_t i = 0; i < test.size(); ++i) {
            unsigned id = test[i];
            printf("%03X  %-9s  %4u  %9u  %8u  %u\n", id, inFilter[id & 0x7FF] ? "yes" : "no", sent[id], acked[id], back[id], wrong[id]);
        }
        unsigned stray = 0;
        for (std::map<unsigned, unsigned>::iterator it = back.begin(); it != back.end(); ++it) {
            if (!sent.count(it->first)) {
                stray += it->second;
            }
        }
        printf("frames received in all: %u (with an ID that was not sent: %u, out of order or repeated per ID: %u)\n",
               static_cast<unsigned>(got.size()), stray, outOfOrder);
        if (!got.empty()) {
            double seconds = (got.back().atMs - got.front().atMs) / 1000.0;
            printf("received over %.2f s", seconds);
            if (seconds > 0) {
                printf(" (%.0f frames per second)", got.size() / seconds);
            }
            printf("\n");
        }
        printf("\nback to configuration mode:\n");
        send(session, opcom::canModeCommand(opcom::CAN_MODE_CONFIGURATION));
        up = alive(session, version);
        printf("  AA at the end: %s\n", up ? "answered" : "NO REPLY");
        printf("session counters: %u bus frames, %u unmatched replies, %u bad-frame reports, %u resyncs\n", session.framesReceived(),
               session.strayReplies(), session.badChecksumReports(), session.parserDesyncs());
        session.stop();
        return up ? 0 : 1;
    } catch (const std::exception &error) {
        printf("failed: %s\n", error.what());
        return 1;
    }
}
