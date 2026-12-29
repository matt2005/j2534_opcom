// SPDX-License-Identifier: GPL-3.0-only
#include "protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace opcom {

Bytes encodeFrame(const Bytes &payload, ChecksumMode mode) {
    Bytes frame;
    unsigned size = static_cast<unsigned>(payload.size());
    if (mode == ChecksumWithLength) {
        frame.push_back(static_cast<unsigned char>(size));
        frame.push_back(static_cast<unsigned char>(size >> 8));
    } else {
        frame.push_back(0);
        frame.push_back(0);
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    unsigned sum = 0;
    for (size_t i = mode == ChecksumWithLength ? 0 : 2; i < frame.size(); ++i) {
        sum += frame[i];
    }
    frame.push_back(static_cast<unsigned char>(sum));
    return frame;
}

void FrameParser::feed(const unsigned char *data, size_t size) {
    buffer_.insert(buffer_.end(), data, data + size);
}

bool FrameParser::next(Bytes &payload) {
    for (;;) {
        if (buffer_.size() < 2) {
            return false;
        }
        unsigned size = buffer_[0] | (static_cast<unsigned>(buffer_[1]) << 8);
        if (size == 0 || size > MAX_PAYLOAD) {
            buffer_.erase(buffer_.begin());
            ++desyncs_;
            continue;
        }
        if (buffer_.size() < size + 3) {
            return false;
        }
        unsigned sum = 0;
        for (unsigned i = 0; i < size + 2; ++i) {
            sum += buffer_[i];
        }
        if (static_cast<unsigned char>(sum) != buffer_[size + 2]) {
            buffer_.erase(buffer_.begin());
            ++badChecksums_;
            ++desyncs_;
            continue;
        }
        payload.assign(buffer_.begin() + 2, buffer_.begin() + 2 + size);
        buffer_.erase(buffer_.begin(), buffer_.begin() + size + 3);
        return true;
    }
}

static void put32(Bytes &out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        out.push_back(static_cast<unsigned char>(value >> (8 * i)));
    }
}

Bytes transmitCommand(uint32_t id, const unsigned char *data, unsigned length) {
    Bytes command;
    command.push_back(0x90);
    put32(command, id);
    command.push_back(static_cast<unsigned char>(length));
    command.insert(command.end(), data, data + length);
    return command;
}

Bytes filterSlotCommand(unsigned slot, uint32_t id) {
    Bytes command;
    command.push_back(0x83);
    command.push_back(static_cast<unsigned char>(slot));
    put32(command, id);
    return command;
}

static Bytes make(std::initializer_list<unsigned char> bytes) {
    return Bytes(bytes);
}

Bytes canModeCommand(unsigned mode) {
    return make({0x82, static_cast<unsigned char>(mode)});
}

// 82 02, the eight 0x83 slots with the given values, 82 01.
static std::vector<Bytes> filterSequence(const uint32_t (&values)[FILTER_SLOTS]) {
    std::vector<Bytes> sequence;
    sequence.push_back(canModeCommand(CAN_MODE_CONFIGURATION));
    for (unsigned slot = 1; slot <= FILTER_SLOTS; ++slot) {
        sequence.push_back(filterSlotCommand(slot, values[slot - 1]));
    }
    sequence.push_back(canModeCommand(CAN_MODE_NORMAL));
    return sequence;
}

std::vector<Bytes> hardwareFilterSequence(const std::vector<unsigned> &ids) {
    uint32_t values[FILTER_SLOTS];
    for (unsigned slot = 1; slot <= FILTER_SLOTS; ++slot) {
        uint32_t value = FILTER_EXACT_MASK;
        if (slot > 2) {
            unsigned filter = slot - 3;
            value = filter < ids.size() ? ids[filter] : ids[0];
        }
        values[slot - 1] = value;
    }
    return filterSequence(values);
}

std::vector<Bytes> acceptAllFilterSequence() {
    uint32_t values[FILTER_SLOTS] = {0, 0, 0, 0, 0, 0, 0, 0};
    return filterSequence(values);
}

std::vector<unsigned> defaultHighSpeedFilterIds() {
    std::vector<unsigned> ids;
    for (unsigned id = 0x7E8; id <= 0x7ED; ++id) {
        ids.push_back(id);
    }
    return ids;
}

std::vector<Bytes> initSequence() {
    std::vector<Bytes> sequence;
    sequence.push_back(make({0xAB}));
    sequence.push_back(make({0xAA}));
    sequence.push_back(make({0xAC, 0x01}));
    sequence.push_back(make({0x74}));
    sequence.push_back(make({0x73, 0x01, 0x00, 0xF6}));
    sequence.push_back(make({0x73, 0x02, 0x30, 0xEC}));
    sequence.push_back(make({0x73, 0x03}));
    sequence.push_back(make({0x8E, 0x02}));
    sequence.push_back(make({0x84, 0x02}));
    return sequence;
}

// From the Zafirab logger's BUS_INIT (gm_logger/interfaces/opcom.py), which took them from the
// original host driver. The 0x81 records are the least certain part: which record belongs to which
// bus is item C2. MS-CAN has a second candidate, `81 06` (95.6 kbit/s label), which is not used.
std::vector<Bytes> busSetup(Bus bus) {
    std::vector<Bytes> sequence;
    if (bus == BusMediumSpeed) {
        sequence.push_back(make({0x20, 0x22}));
        sequence.push_back(make({0x20, 0x24}));
        sequence.push_back(make({0x8E, 0x01}));
        sequence.push_back(make({0x81, 0x08, 0x02, 0x35, 0x01, 0x01, 0x01}));
    } else if (bus == BusSingleWire) {
        sequence.push_back(make({0x20, 0x21}));
        sequence.push_back(make({0x84, 0x03}));
        sequence.push_back(make({0x81, 0x08, 0x04, 0x3C, 0x03, 0x03, 0x03}));
    } else {
        sequence.push_back(make({0x20, 0x22}));
        sequence.push_back(make({0x20, 0x23}));
        sequence.push_back(make({0x8E, 0x01}));
        sequence.push_back(make({0x81, 0x02}));
    }
    return sequence;
}

unsigned busDataRate(Bus bus) {
    return bus == BusMediumSpeed ? 95200 : bus == BusSingleWire ? 33333 : 500000;
}

const char *busName(Bus bus) {
    return bus == BusMediumSpeed ? "MS-CAN" : bus == BusSingleWire ? "single-wire CAN" : "HS-CAN";
}

unsigned char replyCode(unsigned char command) {
    if (command == 0xAA) {
        return 0xEA;
    }
    if (command == 0xAB) {
        return 0xEB;
    }
    return static_cast<unsigned char>(0x40 + command);
}

Expect expectationFor(const Bytes &command) {
    Expect expect;
    expect.first = replyCode(command[0]);
    // The simulator never answers CAN mode requests 01 and 03: the mode wait does not end there.
    // Hardware behaviour is open (item C7), so silence is accepted and traced, not trusted.
    expect.optional = command[0] == 0x82 && command.size() > 1 && (command[1] == 0x01 || command[1] == 0x03);
    return expect;
}

std::string parseVersion(const Bytes &reply) {
    if (reply.size() != 3 || reply[0] != 0xEA) {
        return std::string();
    }
    unsigned minor = reply[2];
    if ((minor >> 4) > 9 || (minor & 0x0F) > 9) {
        return std::string();
    }
    char text[16];
    snprintf(text, sizeof(text), "%u.%02X", static_cast<unsigned>(reply[1]), minor);
    return text;
}

int compareVersion(const std::string &left, const std::string &right) {
    unsigned lm = 0, ln = 0, rm = 0, rn = 0;
    sscanf(left.c_str(), "%u.%u", &lm, &ln);
    sscanf(right.c_str(), "%u.%u", &rm, &rn);
    if (lm != rm) {
        return lm < rm ? -1 : 1;
    }
    if (ln != rn) {
        return ln < rn ? -1 : 1;
    }
    return 0;
}

bool decodeReceive(const Bytes &payload, IdByteOrder order, RxFrame &frame) {
    if (payload.size() < 6 || payload[0] != 0x91) {
        return false;
    }
    unsigned length = payload[5];
    if (length > 8 || payload.size() < 6 + length) {
        return false;
    }
    uint32_t id = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned byte = payload[1 + i];
        id = order == IdBigEndian ? (id << 8) | byte : id | (byte << (8 * i));
    }
    frame.id = id & 0x7FF;
    frame.length = length;
    memset(frame.data, 0, sizeof(frame.data));
    memcpy(frame.data, &payload[6], length);
    frame.timestampUs = 0;
    return true;
}

} // namespace opcom
