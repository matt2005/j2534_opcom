// SPDX-License-Identifier: GPL-3.0-only
#include "session.h"
#include "../common/api_trace.h"
#include <stdexcept>

namespace opcom {

// How long after a missing reply the next command waits before it is sent, so a late reply to the
// first one cannot be taken for the answer to the second.
static const uint32_t LATE_REPLY_GUARD_MS = 100;
static const uint32_t READ_SLICE_MS = 20;
// Frames arriving at STALL_MIN_RATE per second or more, then none for STALL_MS, is worth asking the adapter whether it still answers.
static const unsigned STALL_MIN_RATE = 50;
static const uint32_t STALL_MS = 2000;
static const uint32_t RATE_WINDOW_MS = 1000;

size_t StreamPort::read(unsigned char *data, size_t max, uint32_t timeoutMs) {
    return stream.readSome(data, max, timeoutMs);
}

void StreamPort::write(const unsigned char *data, size_t size) {
    stream.writePaced(data, size, byteGapUs, platform::milliseconds() + writeTimeoutMs);
}

bool StreamPort::alive() {
    return stream.alive();
}

void StreamPort::close() {
    stream.close();
}

Session::Session(Port &port, FrameSink &sink, const Options &options)
    : port_(port),
      sink_(sink),
      options_(options),
      running_(false),
      failed_(false),
      waiting_(false),
      waitCode_(0),
      waitCommand_(0),
      gotReply_(false),
      gotRejection_(false),
      completion_(NULL),
      completing_(false),
      quietUntil_(0),
      quiet_(false),
      badReports_(0),
      stray_(0),
      frames_(0),
      zeroIds_(0),
      undecodable_(0),
      desyncs_(0),
      windowStartMs_(0),
      windowCount_(0),
      previousWindowCount_(0),
      warnedThisWindow_(false),
      peakRate_(0),
      rateWarnings_(0),
      rateAtLastFrame_(0),
      lastFrameMs_(0) {
}

Session::~Session() {
    stop();
}

void Session::start() {
    if (running_) {
        return;
    }
    failed_ = false;
    running_ = true;
    thread_.start(&Session::run, this);
}

void Session::stop() {
    bool wasRunning = running_;
    running_ = false;
    thread_.join();
    if (!wasRunning) {
        return;
    }
    // Received bus frames are not logged one by one (bus rate), so the totals are the record that any arrived.
    diagnostics::traceStep("session ended: %u bus frames received (peak %u per second, %u rate warnings), %u undecodable, "
                           "%u zero ID, %u unmatched replies, %u bad checksum reports from the adapter, %u parser resyncs, "
                           "%u bad checksums",
                           frames_, peakFramesPerSecond(), rateWarnings(), undecodable_, zeroIds_, stray_, badReports_,
                           desyncs_, parser_.badChecksums());
}

bool Session::alive() {
    return running_ && !failed_ && port_.alive();
}

void Session::run(void *self) {
    static_cast<Session *>(self)->loop();
}

void Session::fail(const char *reason) {
    {
        platform::MutexLock lock(replyLock_);
        failed_ = true;
    }
    replyReady_.post();
    diagnostics::traceStep("session failed: %s", reason);
    sink_.onFault(reason);
}

void Session::loop() {
    unsigned char buffer[128];
    while (running_) {
        size_t count = 0;
        try {
            count = port_.read(buffer, sizeof(buffer), READ_SLICE_MS);
        } catch (const std::exception &error) {
            running_ = false;
            fail(error.what());
            return;
        }
        if (!count) {
            continue;
        }
        parser_.feed(buffer, count);
        Bytes payload;
        while (parser_.next(payload)) {
            dispatch(payload);
        }
        desyncs_ = parser_.desyncs();
    }
}

void Session::noteFrame(uint32_t now) {
    bool warn = false;
    unsigned inWindow = 0;
    {
        platform::MutexLock lock(rateLock_);
        uint32_t age = now - windowStartMs_;
        if (!windowStartMs_ || age >= RATE_WINDOW_MS) {
            // A window that ended less than a second ago is still part of the last second; an older one is not.
            previousWindowCount_ = windowStartMs_ && age < 2 * RATE_WINDOW_MS ? windowCount_ : 0;
            windowStartMs_ = now ? now : 1;
            windowCount_ = 0;
            warnedThisWindow_ = false;
        }
        ++windowCount_;
        if (windowCount_ > peakRate_) {
            peakRate_ = windowCount_;
        }
        rateAtLastFrame_ = windowCount_ > previousWindowCount_ ? windowCount_ : previousWindowCount_;
        lastFrameMs_ = now ? now : 1;
        if (windowCount_ >= RX_RATE_WARN_PER_SECOND && !warnedThisWindow_) {
            warnedThisWindow_ = true;
            ++rateWarnings_;
            warn = true;
            inWindow = windowCount_;
        }
    }
    if (warn) {
        diagnostics::traceStep("receive rate: %u bus frames inside one second; this adapter handles about %u per second "
                               "(damaged output from 400, lock-up from 500). Narrow HwFilterIds.",
                               inWindow,
                               RX_RATE_LIMIT_PER_SECOND);
    }
}

unsigned Session::peakFramesPerSecond() {
    platform::MutexLock lock(rateLock_);
    return peakRate_;
}

unsigned Session::rateWarnings() {
    platform::MutexLock lock(rateLock_);
    return rateWarnings_;
}

bool Session::looksStalled(uint32_t now) {
    platform::MutexLock lock(rateLock_);
    return lastFrameMs_ && rateAtLastFrame_ >= STALL_MIN_RATE && now - lastFrameMs_ >= STALL_MS;
}

void Session::clearStallSuspicion() {
    platform::MutexLock lock(rateLock_);
    rateAtLastFrame_ = 0;
}

void Session::dispatch(const Bytes &payload) {
    if (payload[0] == 0x91) {
        if (options_.traceBusFrames) {
            diagnostics::traceFrame(false, &payload[0], static_cast<unsigned>(payload.size()));
        }
        RxFrame frame;
        if (!decodeReceive(payload, options_.idOrder, frame)) {
            ++undecodable_;
            diagnostics::traceFrame(false, &payload[0], static_cast<unsigned>(payload.size()));
            return;
        }
        frame.timestampUs = platform::microseconds();
        ++frames_;
        noteFrame(platform::milliseconds());
        if (frame.id == 0) {
            diagnostics::traceStep("received a frame with ID 0; if every frame does, try RxIdByteOrder=le");
            ++zeroIds_;
        }
        sink_.onFrame(frame);
        return;
    }
    // Replies, rejections and strays, as the payload (length and checksum already removed). Received bus
    // frames (0x91) are left out: they arrive at bus rate and the engine's queues hold them.
    diagnostics::traceFrame(false, &payload[0], static_cast<unsigned>(payload.size()));
    // The adapter's report that it received a frame from us it could not use. The cable sends 7F 7F 00 with
    // length framing (bench) and 7F 7F 7F with payload-only framing. A command
    // has 7F <command> as its rejection and no command is 0x7F, so this never takes a real rejection.
    if (payload.size() == 3 && payload[0] == 0x7F && payload[1] == 0x7F) {
        ++badReports_;
        return;
    }
    bool accepted = false;
    bool rejection = false;
    Completion *completion = NULL;
    {
        platform::MutexLock lock(replyLock_);
        if (waiting_) {
            if (payload[0] == waitCode_) {
                reply_ = payload;
                accepted = true;
            } else if (payload[0] == 0x7F && payload.size() >= 2 && payload[1] == waitCommand_) {
                reply_ = payload;
                rejection = true;
                accepted = true;
            }
            if (accepted) {
                // exec cannot give up or return while completing_ is set, so the hook outlives this call.
                completion = completion_;
                completing_ = completion != NULL;
                gotReply_ = !rejection && !completion;
                gotRejection_ = rejection && !completion;
            }
        }
    }
    if (accepted) {
        if (completion) {
            completion->onReply(rejection ? Rejected : Ok);
            platform::MutexLock lock(replyLock_);
            completing_ = false;
            gotReply_ = !rejection;
            gotRejection_ = rejection;
        }
        replyReady_.post();
    } else {
        ++stray_;
    }
}

Result Session::exec(const Bytes &command, Bytes *reply, Completion *completion) {
    platform::MutexLock command_(commandLock_);
    if (failed_ || !running_) {
        return Failed;
    }
    if (quiet_) {
        uint32_t left = platform::timeLeft(quietUntil_);
        if (left) {
            platform::sleepMs(left);
        }
        quiet_ = false;
    }
    Expect expect = expectationFor(command);
    {
        platform::MutexLock lock(replyLock_);
        waiting_ = true;
        waitCode_ = expect.first;
        waitCommand_ = command[0];
        gotReply_ = false;
        gotRejection_ = false;
        completion_ = completion;
        completing_ = false;
        reply_.clear();
    }
    // Stale posts from a reply that came in after its caller gave up would end the wait early.
    while (replyReady_.waitFor(0)) {
    }
    Bytes frame = encodeFrame(command, options_.checksum);
    diagnostics::traceFrame(true, &frame[0], static_cast<unsigned>(frame.size()));
    try {
        port_.write(&frame[0], frame.size());
    } catch (const std::exception &error) {
        platform::MutexLock lock(replyLock_);
        waiting_ = false;
        completion_ = NULL;
        failed_ = true;
        diagnostics::traceStep("write failed: %s", error.what());
        return Failed;
    }
    uint32_t deadline = platform::milliseconds() + options_.replyTimeoutMs;
    Result result = Silent;
    for (;;) {
        bool busy;
        {
            // The decision to stop waiting is made under the lock dispatch takes to accept a reply, so
            // a reply is either accepted before it (and its hook has run or is running) or not at all.
            platform::MutexLock lock(replyLock_);
            busy = completing_;
            if (!busy && (gotReply_ || gotRejection_ || failed_ || !platform::timeLeft(deadline))) {
                waiting_ = false;
                completion_ = NULL;
                if (failed_) {
                    result = Failed;
                } else if (gotRejection_) {
                    result = Rejected;
                } else if (gotReply_) {
                    result = Ok;
                } else {
                    result = Silent;
                }
                if (reply && (gotReply_ || gotRejection_)) {
                    *reply = reply_;
                }
                break;
            }
        }
        // While the hook runs, the deadline no longer applies: its outcome is the result.
        replyReady_.waitFor(busy ? 1 : platform::timeLeft(deadline));
    }
    if (result == Silent) {
        quiet_ = true;
        quietUntil_ = platform::milliseconds() + LATE_REPLY_GUARD_MS;
    }
    return result;
}

Result Session::transmit(uint32_t id, const unsigned char *data, unsigned length, Completion *completion) {
    return exec(transmitCommand(id, data, length), NULL, completion);
}

} // namespace opcom
