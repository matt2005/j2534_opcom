// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vector>

// ISO 15765-2 transport, host side. The OP-COM adapter only moves raw CAN frames, so segmentation,
// flow control and timing live here. Both machines take the time as an argument (milliseconds,
// wrapping at 32 bits) and never read a clock or touch a port, so they run the same in a unit test.
namespace isotp {

// An 8-byte CAN data field with its used length. Padding is applied by the machine, not the caller.
struct Frame {
    unsigned char data[8];
    unsigned length;
    Frame()
        : length(0) {
        for (unsigned i = 0; i < 8; ++i) {
            data[i] = 0;
        }
    }
};

struct Params {
    unsigned blockSize;    // ISO15765_BS: block size this side asks for when it receives
    unsigned stMin;        // ISO15765_STMIN: separation time this side asks for when it receives
    unsigned blockSizeTx;  // BS_TX: 0..255, or 0xFFFF to use the value in the peer's flow control
    unsigned stMinTx;      // STMIN_TX: 0..255, or 0xFFFF to use the value in the peer's flow control
    unsigned waitLimit;    // ISO15765_WAIT_LIMIT: flow control WAIT frames tolerated, 0 = none
    unsigned padValue;     // ISO15765_PAD_VALUE
    uint32_t nBsMs;        // time to wait for a flow control frame
    uint32_t nCrMs;        // time to wait for the next consecutive frame
    Params();
};

struct Addressing {
    bool extended;         // one address byte ahead of the PCI byte
    unsigned char localExtension;  // expected in received frames
    unsigned char remoteExtension; // put in transmitted frames
    Addressing()
        : extended(false), localExtension(0), remoteExtension(0) {
    }
    unsigned offset() const {
        return extended ? 1 : 0;
    }
};

static const size_t MAX_MESSAGE = 4095;

inline bool expired(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

// Separation time from a flow control byte, in whole milliseconds. 0xF1..0xF9 are 100 to 900
// microseconds, rounded up to 1 ms because the host cannot time less. Reserved values read as the
// ISO maximum, 127 ms.
unsigned separationMs(unsigned stMin);

class Transmitter {
  public:
    enum State { Idle, Ready, AwaitingAck, WaitFlowControl, WaitSeparation, Done, Failed };
    Transmitter();
    // False for an empty or over-long payload. pad pads every frame to eight bytes.
    bool begin(const Addressing &addressing,
               const Params &params,
               const std::vector<unsigned char> &payload,
               bool pad,
               uint32_t now);
    State state() const {
        return state_;
    }
    bool active() const {
        return state_ != Idle && state_ != Done && state_ != Failed;
    }
    // True when a frame should be handed to the bus now.
    bool frameDue(uint32_t now) const;
    // Builds the due frame and waits for frameSent().
    bool nextFrame(Frame &frame, uint32_t now);
    void frameSent(bool delivered, uint32_t now);
    // Feeds a flow control frame. False when the frame is not one this machine is waiting for.
    bool onFlowControl(const Frame &frame, uint32_t now);
    void poll(uint32_t now);
    // The time the machine next needs attention, if it is waiting on a timer.
    bool deadline(uint32_t &when) const;
    void reset();

  private:
    Addressing addressing_;
    Params params_;
    std::vector<unsigned char> payload_;
    size_t position_;
    unsigned sequence_;
    unsigned blockSize_;
    unsigned blockLeft_;
    unsigned separation_;
    unsigned waits_;
    bool pad_;
    bool single_;
    bool first_;
    bool lastWasFirst_;
    bool early_;
    Frame earlyFrame_;
    State state_;
    uint32_t when_;
    void finishFrame(Frame &frame) const;
};

struct ReceiveResult {
    bool consumed;        // the frame belonged to this channel's receive side
    bool startOfMessage;  // a first frame began a multi-frame message
    bool complete;        // message holds a whole message
    bool sendFlowControl; // flowControl is to be sent
    bool aborted;         // a message in progress was dropped (bad sequence)
    std::vector<unsigned char> message;
    Frame flowControl;
    ReceiveResult()
        : consumed(false),
          startOfMessage(false),
          complete(false),
          sendFlowControl(false),
          aborted(false) {
    }
};

class Receiver {
  public:
    Receiver();
    // Feeds one received frame. Flow control frames are not handled here: the channel gives them
    // to its Transmitter first.
    void onFrame(const Addressing &addressing,
                 const Params &params,
                 bool pad,
                 const Frame &frame,
                 uint32_t now,
                 ReceiveResult &result);
    // Drops a message that waited longer than nCr for its next frame. True when it did.
    bool poll(uint32_t now);
    bool deadline(uint32_t &when) const;
    bool receiving() const {
        return receiving_;
    }
    void reset();

  private:
    std::vector<unsigned char> buffer_;
    size_t expected_;
    unsigned sequence_;
    unsigned blockLeft_;
    unsigned blockSize_;
    bool receiving_;
    uint32_t when_;
    uint32_t nCrMs_;
};

} // namespace isotp
