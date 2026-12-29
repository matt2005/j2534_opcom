// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../platform/platform.h"
#include "protocol.h"
#include <string>

namespace opcom {

// Byte transport under a Session. The driver uses a serial port or TCP socket (platform::Stream);
// tests use an in-memory adapter model.
class Port {
  public:
    virtual ~Port() {
    }
    // Up to max bytes, 0 when nothing arrived in timeoutMs. Throws when the transport has failed.
    virtual size_t read(unsigned char *data, size_t max, uint32_t timeoutMs) = 0;
    virtual void write(const unsigned char *data, size_t size) = 0;
    virtual bool alive() = 0;
    virtual void close() = 0;
};

class StreamPort : public Port {
  public:
    platform::Stream stream;
    uint32_t writeTimeoutMs;
    // Pause between the bytes of a frame, which go out one per write (see platform::writePacedWith).
    uint32_t byteGapUs;
    StreamPort(uint32_t timeoutMs, uint32_t gapUs)
        : writeTimeoutMs(timeoutMs), byteGapUs(gapUs) {
    }
    size_t read(unsigned char *data, size_t max, uint32_t timeoutMs);
    void write(const unsigned char *data, size_t size);
    bool alive();
    void close();
};

// Receives what the adapter sends unasked. Called on the session's reader thread: it must not
// call Session::exec, which waits for that same thread.
class FrameSink {
  public:
    virtual ~FrameSink() {
    }
    virtual void onFrame(const RxFrame &frame) = 0;
    // The transport failed. The session has stopped.
    virtual void onFault(const char *reason) = 0;
};

enum Result {
    Ok,
    Silent,    // no reply in time (accepted only for an Expect marked optional)
    Rejected,  // the adapter answered 7F <command> 12, "unsupported"
    Mismatch,  // a reply arrived but not the one this command gets
    Failed     // the transport is down
};

// Runs on the session's reader thread the moment a command's reply is accepted, before the next
// payload is dispatched. Whatever it queues therefore comes ahead of every frame that arrived behind
// the reply, even one in the same read. It runs exactly when exec returns Ok or Rejected, and has
// finished by then; for any other result the caller does the work itself. It must not call exec.
class Completion {
  public:
    virtual ~Completion() {
    }
    virtual void onReply(Result result) = 0;
};

struct Options {
    ChecksumMode checksum;
    IdByteOrder idOrder;
    uint32_t replyTimeoutMs;
    // Trace the payload of every received bus frame. Off by default: at bus rate it is a file write per frame.
    bool traceBusFrames;
    Options()
        : checksum(ChecksumWithLength), idOrder(IdBigEndian), replyTimeoutMs(500), traceBusFrames(false) {
    }
};

class Session {
  public:
    Session(Port &port, FrameSink &sink, const Options &options);
    ~Session();
    void start();
    void stop();
    bool alive();
    // Sends one command and waits for its reply, which is stored in reply when given. One command
    // is in flight at a time; later callers wait their turn.
    Result exec(const Bytes &command, Bytes *reply = NULL, Completion *completion = NULL);
    // 0x90, accepted only on the D0 reply. Ok means the adapter took the frame, not that the bus
    // acknowledged it.
    Result transmit(uint32_t id, const unsigned char *data, unsigned length, Completion *completion = NULL);

    unsigned badChecksumReports() const {
        return badReports_;
    }
    unsigned strayReplies() const {
        return stray_;
    }
    unsigned framesReceived() const {
        return frames_;
    }
    unsigned zeroIdFrames() const {
        return zeroIds_;
    }
    // Received-frame payloads (0x91) that did not decode: too short, or a length above 8.
    unsigned undecodableFrames() const {
        return undecodable_;
    }
    unsigned parserDesyncs() const {
        return desyncs_;
    }
    // Received bus frames per second: the most frames seen inside one second, and how many times that went past
    // RX_RATE_WARN_PER_SECOND (each second warns once, in the trace).
    unsigned peakFramesPerSecond();
    unsigned rateWarnings();
    // True when frames were arriving fast (STALL_MIN_RATE per second or more) and then stopped for STALL_MS. A quiet bus
    // does that too (ignition off), so the caller checks that the adapter still answers before calling it a lock-up.
    bool looksStalled(uint32_t now);
    // The adapter answered after a stall: the bus is just quiet. Forget the suspicion until frames come again.
    void clearStallSuspicion();

  private:
    Port &port_;
    FrameSink &sink_;
    Options options_;
    FrameParser parser_;
    platform::Thread thread_;
    platform::Mutex commandLock_;
    platform::Mutex replyLock_;
    platform::Semaphore replyReady_;
    bool running_;
    bool failed_;
    bool waiting_;
    unsigned char waitCode_;
    unsigned char waitCommand_;
    bool gotReply_;
    bool gotRejection_;
    // Set with waiting_: the hook to run on the reader thread, and whether it is running now.
    Completion *completion_;
    bool completing_;
    Bytes reply_;
    uint32_t quietUntil_;
    bool quiet_;
    unsigned badReports_;
    unsigned stray_;
    unsigned frames_;
    unsigned zeroIds_;
    unsigned undecodable_;
    unsigned desyncs_;
    // Receive rate, written by the reader thread and read by the engine's scheduler.
    platform::Mutex rateLock_;
    uint32_t windowStartMs_;
    unsigned windowCount_;
    unsigned previousWindowCount_;
    bool warnedThisWindow_;
    unsigned peakRate_;
    unsigned rateWarnings_;
    unsigned rateAtLastFrame_;
    uint32_t lastFrameMs_;
    void noteFrame(uint32_t now);
    static void run(void *self);
    void loop();
    void dispatch(const Bytes &payload);
    void fail(const char *reason);
};

} // namespace opcom
