// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../include/j2534.h"
#include "../opcom/session.h"
#include "isotp.h"
#include "settings.h"
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace host {

// A J2534 message as the engine stores it. data holds the CAN ID (4 bytes, big endian) first.
struct Message {
    J2534_ULONG protocol;
    J2534_ULONG rxStatus;
    J2534_ULONG txFlags;
    J2534_ULONG timestamp;
    J2534_ULONG extraIndex;
    J2534_ULONG handle;
    std::vector<unsigned char> data;
    Message()
        : protocol(0), rxStatus(0), txFlags(0), timestamp(0), extraIndex(0), handle(0) {
    }
};

// The J2534 behaviour the OP-COM adapter does not have: message filters, ISO 15765 transport,
// periodic messages, timestamps and transmit confirmation. It sits on an opcom::Session, which
// moves raw CAN frames. One scheduler thread owns all transmitting, so a frame is never sent
// from the adapter's reader thread (which would wait on itself for the reply).
class Engine : public opcom::FrameSink {
  public:
    // port is owned by the caller and must outlive the engine. The engine never opens or closes it.
    Engine(opcom::Port &port, const Settings &settings);
    ~Engine();

    // Starts the session, runs the adapter init and checks the firmware version.
    // On failure the detail says why and the engine is stopped.
    J2534_LONG open(std::string &detail);
    void close();
    bool alive();
    // Why the engine stopped answering (the adapter locked up, or the cable went), worded for PassThruGetLastError and
    // with the recovery step in it. Empty while the engine is healthy.
    std::string faultMessage();
    const std::string &firmware() const {
        return firmware_;
    }

    J2534_LONG connect(J2534_ULONG protocol,
                       J2534_ULONG flags,
                       J2534_ULONG baud,
                       const std::vector<J2534_ULONG> &pins,
                       J2534_ULONG &channel,
                       std::string &detail);
    J2534_LONG logicalConnect(J2534_ULONG physical,
                              J2534_ULONG protocol,
                              J2534_ULONG flags,
                              const ISO15765_CHANNEL_DESCRIPTOR &descriptor,
                              bool legacy,
                              J2534_ULONG &channel);
    J2534_LONG disconnect(J2534_ULONG channel, bool logical);
    // The protocol and parent of a channel. ERR_INVALID_CHANNEL_ID when there is none.
    J2534_LONG describe(J2534_ULONG channel, J2534_ULONG &protocol, J2534_ULONG &parent);

    // Takes up to max messages. With a timeout it waits for max messages or the time to run out.
    J2534_LONG read(J2534_ULONG channel,
                    std::vector<Message> &out,
                    J2534_ULONG max,
                    J2534_ULONG timeoutMs);
    // Puts messages taken[from..] back at the head of the queue, in order.
    void restore(J2534_ULONG channel, const std::vector<Message> &taken, size_t from);
    J2534_LONG queue(J2534_ULONG channel, const Message &message, std::string &detail);
    // Channels that hold messages, once threshold of them do or the time runs out.
    J2534_LONG select(std::vector<J2534_ULONG> &channels, J2534_ULONG threshold, J2534_ULONG timeoutMs);

    J2534_LONG startFilter(J2534_ULONG channel,
                           J2534_ULONG type,
                           const Message &mask,
                           const Message &pattern,
                           J2534_ULONG &filter);
    J2534_LONG stopFilter(J2534_ULONG channel, J2534_ULONG filter);
    J2534_LONG startPeriodic(J2534_ULONG channel,
                             const Message &message,
                             J2534_ULONG interval,
                             J2534_ULONG &id,
                             std::string &detail);
    J2534_LONG stopPeriodic(J2534_ULONG channel, J2534_ULONG id);

    J2534_LONG getConfig(J2534_ULONG channel, J2534_ULONG parameter, J2534_ULONG &value);
    J2534_LONG setConfig(J2534_ULONG channel, J2534_ULONG parameter, J2534_ULONG value);
    // CLEAR_TX_QUEUE, CLEAR_RX_QUEUE, CLEAR_PERIODIC_MSGS, CLEAR_MSG_FILTERS, BUS_ON.
    J2534_LONG clear(J2534_ULONG channel, J2534_ULONG operation);

    // While armed, a wait in progress (or one that begins) ends early, as if its time ran out.
    void wake(bool armed);

    // opcom::FrameSink
    void onFrame(const opcom::RxFrame &frame);
    void onFault(const char *reason);

    // Counters for the trace and the tests.
    unsigned droppedFrames() const {
        return dropped_;
    }
    opcom::Session &session() {
        return session_;
    }

  private:
    struct Filter {
        J2534_ULONG id;
        J2534_ULONG type;
        std::vector<unsigned char> mask;
        std::vector<unsigned char> pattern;
    };
    struct Periodic {
        J2534_ULONG id;
        Message message;
        uint32_t interval;
        uint32_t next;
        bool inFlight;
    };
    struct Channel {
        J2534_ULONG id;
        J2534_ULONG protocol;
        J2534_ULONG parent;
        J2534_ULONG flags;
        opcom::Bus bus;
        J2534_ULONG dataRate;
        // The hardware filter this connect programmed: the IDs (empty with hardwareAll or when none was programmed).
        std::vector<unsigned> hardwareIds;
        bool hardwareAll;
        bool hardwareFilter;
        std::deque<Message> received;
        bool overflow;
        std::map<J2534_ULONG, J2534_ULONG> config;
        // Physical CAN channel.
        std::vector<Filter> filters;
        std::vector<Periodic> periodic;
        // ISO 15765 logical channel.
        uint32_t localId;
        uint32_t remoteId;
        J2534_ULONG remoteFlags;
        isotp::Addressing addressing;
        isotp::Params params;
        isotp::Transmitter transmitter;
        isotp::Receiver receiver;
        std::deque<Message> sendQueue;
        Message sending;
        bool legacy;
        Channel()
            : id(0), protocol(0), parent(0), flags(0), bus(opcom::BusHighSpeed), dataRate(0),
              hardwareAll(false), hardwareFilter(false), overflow(false), localId(0), remoteId(0),
              remoteFlags(0), legacy(false) {
        }
    };
    enum OutKind { OutRaw, OutPeriodic, OutIsoData, OutIsoFlow };
    struct Out {
        OutKind kind;
        J2534_ULONG channel;
        J2534_ULONG object;
        uint32_t id;
        isotp::Frame frame;
        Message message;
        Out()
            : kind(OutRaw), channel(0), object(0), id(0) {
        }
    };

    // Completes a frame the scheduler sent, on the session's reader thread when the adapter accepts it.
    class Sent : public opcom::Completion {
      public:
        Sent(Engine &engine, const Out &out)
            : engine_(engine), out_(out) {
        }
        void onReply(opcom::Result result);

      private:
        Engine &engine_;
        const Out &out_;
    };

    opcom::Session session_;
    Settings settings_;
    platform::Mutex lock_;
    platform::Semaphore rxSignal_;
    platform::Semaphore work_;
    platform::Thread scheduler_;
    std::map<J2534_ULONG, Channel> channels_;
    std::deque<Out> out_;
    std::string firmware_;
    J2534_ULONG nextId_;
    bool running_;
    bool faulted_;
    std::string faultMessage_;
    bool wakeArmed_;
    unsigned dropped_;

    static void schedulerEntry(void *self);
    void schedulerLoop();
    // Under lock_: timers and state machines, queueing the frames that are due. Sets when to the
    // time the next timer needs attention and returns true when there is one.
    bool service(uint32_t now, uint32_t &when);
    void completeOut(const Out &out, bool delivered, uint32_t now);
    void finishIsoTransmit(Channel &channel, uint32_t now);
    void finishIsoIfDone(Channel &channel, uint32_t now);
    void deliverRaw(Channel &channel, const opcom::RxFrame &frame);
    bool passes(const Channel &channel, const std::vector<unsigned char> &data) const;
    void push(Channel &channel, const Message &message);
    Channel *physical();
    Channel *find(J2534_ULONG id);
    J2534_ULONG newId();
    bool transmitAllowed(std::string &detail) const;
    J2534_LONG validateRaw(const Channel &channel, const Message &message) const;
    J2534_LONG validateIso(const Channel &channel, const Message &message) const;
    void applyIsoParams(Channel &channel);
    J2534_LONG setupBus(opcom::Bus bus, std::string &detail, std::vector<unsigned> &filterIds, bool &filterAll,
                        bool &filtered);
    // Asks the adapter something it always answers. When it does not, it has locked up: faults the engine with the recovery
    // message and returns false. Not under lock_.
    bool adapterAnswers();
    // Idle-time check for a lock-up while receiving: frames were arriving fast and have stopped.
    void watchdog();
    void declareLockedUp();
    bool runSetup(const opcom::Bytes &command, std::string &detail);
    // Asks the CAN module for configuration mode so it stops receiving. Without it the adapter keeps sending
    // bus frames after the host has gone, and the next open meets that stream (bench).
    // Not under lock_: the reply comes in on the reader thread.
    void stopReceiving();
};

} // namespace host
