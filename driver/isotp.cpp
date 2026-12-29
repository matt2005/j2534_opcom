// SPDX-License-Identifier: GPL-3.0-only
#include "isotp.h"
#include <algorithm>

namespace isotp {

Params::Params()
    : blockSize(0),
      stMin(0),
      blockSizeTx(0xFFFF),
      stMinTx(0xFFFF),
      waitLimit(0),
      padValue(0),
      nBsMs(1000),
      nCrMs(1000) {
}

unsigned separationMs(unsigned stMin) {
    if (stMin <= 0x7F) {
        return stMin;
    }
    if (stMin >= 0xF1 && stMin <= 0xF9) {
        return 1;
    }
    return 127;
}

static const unsigned PCI_SINGLE = 0x00;
static const unsigned PCI_FIRST = 0x10;
static const unsigned PCI_CONSECUTIVE = 0x20;
static const unsigned PCI_FLOW = 0x30;

Transmitter::Transmitter()
    : position_(0),
      sequence_(0),
      blockSize_(0),
      blockLeft_(0),
      separation_(0),
      waits_(0),
      pad_(false),
      single_(false),
      first_(true),
      lastWasFirst_(false),
      early_(false),
      state_(Idle),
      when_(0) {
}

void Transmitter::reset() {
    early_ = false;
    payload_.clear();
    position_ = 0;
    state_ = Idle;
}

bool Transmitter::begin(const Addressing &addressing,
                        const Params &params,
                        const std::vector<unsigned char> &payload,
                        bool pad,
                        uint32_t now) {
    if (payload.empty() || payload.size() > MAX_MESSAGE) {
        return false;
    }
    addressing_ = addressing;
    params_ = params;
    payload_ = payload;
    position_ = 0;
    sequence_ = 1;
    waits_ = 0;
    blockSize_ = 0;
    blockLeft_ = 0;
    early_ = false;
    pad_ = pad;
    first_ = true;
    single_ = payload.size() <= 7u - addressing.offset();
    state_ = Ready;
    when_ = now;
    return true;
}

bool Transmitter::frameDue(uint32_t now) const {
    return state_ == Ready || (state_ == WaitSeparation && expired(now, when_));
}

void Transmitter::finishFrame(Frame &frame) const {
    if (pad_ && frame.length < 8) {
        for (unsigned i = frame.length; i < 8; ++i) {
            frame.data[i] = static_cast<unsigned char>(params_.padValue);
        }
        frame.length = 8;
    }
}

bool Transmitter::nextFrame(Frame &frame, uint32_t now) {
    if (!frameDue(now)) {
        return false;
    }
    frame = Frame();
    lastWasFirst_ = false;
    unsigned offset = addressing_.offset();
    if (offset) {
        frame.data[0] = addressing_.remoteExtension;
    }
    size_t left = payload_.size() - position_;
    if (single_) {
        frame.data[offset] = static_cast<unsigned char>(PCI_SINGLE | left);
        std::copy(payload_.begin(), payload_.end(), frame.data + offset + 1);
        frame.length = offset + 1 + static_cast<unsigned>(left);
        position_ = payload_.size();
    } else if (first_) {
        frame.data[offset] = static_cast<unsigned char>(PCI_FIRST | (payload_.size() >> 8));
        frame.data[offset + 1] = static_cast<unsigned char>(payload_.size() & 0xFF);
        unsigned room = 8 - offset - 2;
        std::copy(payload_.begin(), payload_.begin() + room, frame.data + offset + 2);
        frame.length = 8;
        position_ = room;
        first_ = false;
        lastWasFirst_ = true;
    } else {
        frame.data[offset] = static_cast<unsigned char>(PCI_CONSECUTIVE | (sequence_ & 0x0F));
        sequence_ = (sequence_ + 1) & 0x0F;
        unsigned room = 8 - offset - 1;
        unsigned count = static_cast<unsigned>(std::min<size_t>(room, left));
        std::copy(payload_.begin() + position_, payload_.begin() + position_ + count,
                  frame.data + offset + 1);
        frame.length = offset + 1 + count;
        position_ += count;
    }
    finishFrame(frame);
    state_ = AwaitingAck;
    return true;
}

void Transmitter::frameSent(bool delivered, uint32_t now) {
    if (state_ != AwaitingAck) {
        return;
    }
    if (!delivered) {
        state_ = Failed;
        return;
    }
    if (position_ >= payload_.size()) {
        state_ = Done;
        return;
    }
    if (lastWasFirst_ || (blockSize_ && --blockLeft_ == 0)) {
        // The first frame, or the last of a block, went out: the receiver must now say how to
        // continue. Its answer can already be here, because the reader thread sees it as soon as
        // it is on the bus, which can be before the adapter's acknowledgement is handled.
        state_ = WaitFlowControl;
        when_ = now + params_.nBsMs;
        if (early_) {
            early_ = false;
            onFlowControl(earlyFrame_, now);
        }
        return;
    }
    state_ = WaitSeparation;
    when_ = now + separation_;
}

bool Transmitter::onFlowControl(const Frame &frame, uint32_t now) {
    unsigned offset = addressing_.offset();
    bool flowFrame = frame.length >= offset + 3 && (frame.data[offset] & 0xF0) == PCI_FLOW;
    if (state_ == AwaitingAck && flowFrame && !early_ &&
        (lastWasFirst_ || (blockSize_ && blockLeft_ == 1))) {
        // Answer to the frame still being acknowledged; frameSent() applies it.
        early_ = true;
        earlyFrame_ = frame;
        return true;
    }
    if (state_ != WaitFlowControl || !flowFrame) {
        return false;
    }
    unsigned status = frame.data[offset] & 0x0F;
    if (status == 0) {
        unsigned fcBlock = frame.data[offset + 1];
        unsigned fcSeparation = frame.data[offset + 2];
        blockSize_ = params_.blockSizeTx == 0xFFFF ? fcBlock : params_.blockSizeTx;
        unsigned stMin = params_.stMinTx == 0xFFFF ? fcSeparation : params_.stMinTx;
        separation_ = separationMs(stMin);
        blockLeft_ = blockSize_;
        state_ = WaitSeparation;
        when_ = now;
    } else if (status == 1) {
        if (++waits_ > params_.waitLimit) {
            state_ = Failed;
        } else {
            when_ = now + params_.nBsMs;
        }
    } else {
        state_ = Failed;
    }
    return true;
}

void Transmitter::poll(uint32_t now) {
    if (state_ == WaitFlowControl && expired(now, when_)) {
        state_ = Failed;
    }
}

bool Transmitter::deadline(uint32_t &when) const {
    if (state_ == WaitFlowControl || state_ == WaitSeparation) {
        when = when_;
        return true;
    }
    return false;
}

Receiver::Receiver()
    : expected_(0),
      sequence_(0),
      blockLeft_(0),
      blockSize_(0),
      receiving_(false),
      when_(0),
      nCrMs_(1000) {
}

void Receiver::reset() {
    buffer_.clear();
    receiving_ = false;
}

void Receiver::onFrame(const Addressing &addressing,
                       const Params &params,
                       bool pad,
                       const Frame &frame,
                       uint32_t now,
                       ReceiveResult &result) {
    unsigned offset = addressing.offset();
    if (frame.length <= offset) {
        return;
    }
    if (addressing.extended && frame.data[0] != addressing.localExtension) {
        return;
    }
    unsigned pci = frame.data[offset];
    unsigned type = pci & 0xF0;
    if (type == PCI_SINGLE) {
        unsigned size = pci & 0x0F;
        if (size == 0 || size > 7u - offset || frame.length < offset + 1 + size) {
            return;
        }
        result.consumed = true;
        if (receiving_) {
            result.aborted = true;
            reset();
        }
        result.complete = true;
        result.message.assign(frame.data + offset + 1, frame.data + offset + 1 + size);
    } else if (type == PCI_FIRST) {
        if (frame.length < 8 || frame.length < offset + 2) {
            return;
        }
        size_t size = (static_cast<size_t>(pci & 0x0F) << 8) | frame.data[offset + 1];
        unsigned room = 8 - offset - 2;
        if (size <= 7u - offset) {
            return;
        }
        result.consumed = true;
        if (receiving_) {
            result.aborted = true;
        }
        buffer_.assign(frame.data + offset + 2, frame.data + offset + 2 + room);
        expected_ = size;
        sequence_ = 1;
        blockSize_ = params.blockSize;
        blockLeft_ = blockSize_;
        nCrMs_ = params.nCrMs;
        receiving_ = true;
        when_ = now + nCrMs_;
        result.startOfMessage = true;
        result.sendFlowControl = true;
        Frame &fc = result.flowControl;
        if (addressing.extended) {
            fc.data[0] = addressing.remoteExtension;
        }
        fc.data[offset] = static_cast<unsigned char>(PCI_FLOW);
        fc.data[offset + 1] = static_cast<unsigned char>(params.blockSize);
        fc.data[offset + 2] = static_cast<unsigned char>(params.stMin);
        fc.length = offset + 3;
    } else if (type == PCI_CONSECUTIVE) {
        if (!receiving_) {
            return;
        }
        result.consumed = true;
        if ((pci & 0x0F) != (sequence_ & 0x0F)) {
            result.aborted = true;
            reset();
            return;
        }
        sequence_ = (sequence_ + 1) & 0x0F;
        size_t left = expected_ - buffer_.size();
        unsigned available = frame.length - offset - 1;
        size_t count = std::min<size_t>(std::min<size_t>(left, 7u - offset), available);
        buffer_.insert(buffer_.end(), frame.data + offset + 1, frame.data + offset + 1 + count);
        when_ = now + nCrMs_;
        if (buffer_.size() >= expected_) {
            result.complete = true;
            result.message.swap(buffer_);
            reset();
            return;
        }
        if (blockSize_ && --blockLeft_ == 0) {
            blockLeft_ = blockSize_;
            result.sendFlowControl = true;
            Frame &fc = result.flowControl;
            if (addressing.extended) {
                fc.data[0] = addressing.remoteExtension;
            }
            fc.data[offset] = static_cast<unsigned char>(PCI_FLOW);
            fc.data[offset + 1] = static_cast<unsigned char>(params.blockSize);
            fc.data[offset + 2] = static_cast<unsigned char>(params.stMin);
            fc.length = offset + 3;
        }
    }
    if (result.sendFlowControl && pad && result.flowControl.length < 8) {
        for (unsigned i = result.flowControl.length; i < 8; ++i) {
            result.flowControl.data[i] = static_cast<unsigned char>(params.padValue);
        }
        result.flowControl.length = 8;
    }
}

bool Receiver::poll(uint32_t now) {
    if (receiving_ && expired(now, when_)) {
        reset();
        return true;
    }
    return false;
}

bool Receiver::deadline(uint32_t &when) const {
    if (receiving_) {
        when = when_;
        return true;
    }
    return false;
}

} // namespace isotp
