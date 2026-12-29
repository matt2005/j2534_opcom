// SPDX-License-Identifier: GPL-3.0-only
#include "engine.h"
#include "../common/api_trace.h"
#include <algorithm>
#include <stdexcept>

namespace host {

static const unsigned MAX_RX_MESSAGES = 1024;
static const size_t MAX_OUT_FRAMES = 256;
static const size_t MAX_ISO_QUEUE = 32;
static const size_t MAX_FILTERS = 32;
static const size_t MAX_PERIODIC = 10;
static const uint32_t SCHEDULER_SLICE_MS = 50;
// After a power-up the adapter can lose the first command while it starts (every first open after a replug on the bench,
// 2026-12-11); the probe's 300 ms listen before its first query avoided it. Wait this long and ask once more.
static const uint32_t FIRST_COMMAND_RETRY_MS = 300;
// PassThruGetLastError holds 79 characters, and the status prefix takes six of them.
static const char *const LOCKED_UP_MESSAGE = "adapter locked up: unplug it from USB and the car, replug, reopen";
static const char *const CABLE_LOST_MESSAGE = "cable disconnected or failed: replug it (USB and car), reopen";
static const char *const NO_REPLY_MESSAGE = "no reply from adapter; check cable, or unplug USB and car ends, retry";

static opcom::Options optionsFrom(const Settings &settings) {
    opcom::Options options;
    options.checksum = settings.checksum;
    options.idOrder = settings.idOrder;
    options.replyTimeoutMs = settings.replyTimeout;
    options.traceBusFrames = settings.logBusFrames;
    return options;
}

static uint32_t idOf(const unsigned char *bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) | bytes[3];
}

static void putId(std::vector<unsigned char> &data, uint32_t id) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        data.push_back(static_cast<unsigned char>(id >> shift));
    }
}

Engine::Engine(opcom::Port &port, const Settings &settings)
    : session_(port, *this, optionsFrom(settings)),
      settings_(settings),
      nextId_(0x200),
      running_(false),
      faulted_(false),
      wakeArmed_(false),
      dropped_(0) {
}

Engine::~Engine() {
    close();
}

J2534_ULONG Engine::newId() {
    ++nextId_;
    if (!nextId_) {
        ++nextId_;
    }
    return nextId_;
}

Engine::Channel *Engine::find(J2534_ULONG id) {
    std::map<J2534_ULONG, Channel>::iterator found = channels_.find(id);
    return found == channels_.end() ? NULL : &found->second;
}

// An application that wants an ID the adapter's hardware filter does not pass would wait for frames that never come.
static void warnIfNotInHardwareFilter(const std::vector<unsigned> &passed, uint32_t id, const char *what) {
    for (size_t i = 0; i < passed.size(); ++i) {
        if (passed[i] == (id & 0x7FF)) {
            return;
        }
    }
    diagnostics::traceStep("%s ID %03X is not in the adapter's hardware filter, so its frames will not arrive; set HwFilterIds "
                           "to include it (at most six IDs), or HwFilterIds=all (the adapter handles about %u frames per second)",
                           what,
                           static_cast<unsigned>(id & 0x7FF),
                           opcom::RX_RATE_LIMIT_PER_SECOND);
}

static uint32_t idOf(const Message &message) {
    uint32_t id = 0;
    for (size_t i = 0; i < 4 && i < message.data.size(); ++i) {
        id = (id << 8) | message.data[i];
    }
    return id;
}

Engine::Channel *Engine::physical() {
    for (std::map<J2534_ULONG, Channel>::iterator it = channels_.begin(); it != channels_.end(); ++it) {
        if (it->second.protocol == CAN && !it->second.parent) {
            return &it->second;
        }
    }
    return NULL;
}

bool Engine::transmitAllowed(std::string &detail) const {
    if (!settings_.allowTransmit) {
        detail = "transmit is disabled; set AllowTransmit=1 under [opcom] in opcom.ini";
        return false;
    }
    return true;
}

static std::string describeCommand(const opcom::Bytes &command, const char *outcome) {
    char text[80];
    unsigned argument = command.size() > 1 ? command[1] : 0;
    platform::format(text, sizeof(text), "adapter command %02X %02X: %s", command[0], argument, outcome);
    return text;
}

J2534_LONG Engine::open(std::string &detail) {
    session_.start();
    std::vector<opcom::Bytes> sequence = opcom::initSequence();
    std::string version;
    for (size_t i = 0; i < sequence.size(); ++i) {
        opcom::Bytes reply;
        opcom::Result result = session_.exec(sequence[i], &reply);
        if (i == 0 && result == opcom::Silent) {
            // AB only reads, so asking again is safe.
            diagnostics::traceStep("no reply to the first command; waiting %u ms and asking once more",
                                   static_cast<unsigned>(FIRST_COMMAND_RETRY_MS));
            platform::sleepMs(FIRST_COMMAND_RETRY_MS);
            result = session_.exec(sequence[i], &reply);
        }
        if (result != opcom::Ok) {
            bool silent = result == opcom::Silent || result == opcom::Failed;
            detail = i == 0 && silent ? std::string(NO_REPLY_MESSAGE)
                                      : describeCommand(sequence[i], silent ? "no reply" : "rejected");
            session_.stop();
            return silent ? ERR_DEVICE_NOT_CONNECTED : ERR_OPEN_FAILED;
        }
        if (sequence[i][0] == 0xAA) {
            version = opcom::parseVersion(reply);
        }
    }
    if (version.empty()) {
        detail = "the adapter did not report a firmware version";
        session_.stop();
        return ERR_OPEN_FAILED;
    }
    if (opcom::compareVersion(version, settings_.firmwareMin) < 0) {
        detail = "adapter firmware " + version + " is older than FirmwareMin " + settings_.firmwareMin;
        session_.stop();
        return ERR_OPEN_FAILED;
    }
    firmware_ = version;
    {
        platform::MutexLock lock(lock_);
        faulted_ = false;
        faultMessage_.clear();
        running_ = true;
    }
    scheduler_.start(&Engine::schedulerEntry, this);
    return STATUS_NOERROR;
}

void Engine::close() {
    bool connected;
    {
        platform::MutexLock lock(lock_);
        connected = physical() != NULL && !faulted_;
        running_ = false;
        wakeArmed_ = true;
    }
    work_.post();
    rxSignal_.post();
    scheduler_.join();
    if (connected) {
        stopReceiving();
    }
    session_.stop();
    platform::MutexLock lock(lock_);
    channels_.clear();
    out_.clear();
}

std::string Engine::faultMessage() {
    platform::MutexLock lock(lock_);
    return faultMessage_;
}

void Engine::declareLockedUp() {
    {
        platform::MutexLock lock(lock_);
        if (faulted_) {
            return;
        }
        faulted_ = true;
        faultMessage_ = LOCKED_UP_MESSAGE;
    }
    diagnostics::traceStep("the adapter stopped answering while connected. It can lock up when it receives more than about "
                           "%u frames per second on HS-CAN (docs/opcom-protocol.md, Hardware limit). Recovery: unplug the "
                           "cable from USB and from the vehicle, wait a few seconds, plug both back in, then reopen.",
                           opcom::RX_RATE_LIMIT_PER_SECOND);
    work_.post();
    rxSignal_.post();
}

bool Engine::adapterAnswers() {
    if (session_.exec(opcom::Bytes(1, 0xAA)) == opcom::Ok) {
        return true;
    }
    declareLockedUp();
    return false;
}

void Engine::watchdog() {
    {
        platform::MutexLock lock(lock_);
        if (!running_ || faulted_ || !physical()) {
            return;
        }
    }
    if (!session_.looksStalled(platform::milliseconds())) {
        return;
    }
    // A quiet bus (ignition off) stops frames too, so ask the adapter before calling it a lock-up.
    if (adapterAnswers()) {
        diagnostics::traceStep("bus frames stopped but the adapter answers: the bus is quiet");
        session_.clearStallSuspicion();
    }
}

bool Engine::alive() {
    platform::MutexLock lock(lock_);
    return running_ && !faulted_ && session_.alive();
}

void Engine::onFault(const char *) {
    {
        platform::MutexLock lock(lock_);
        faulted_ = true;
        if (faultMessage_.empty()) {
            faultMessage_ = CABLE_LOST_MESSAGE;
        }
    }
    work_.post();
    rxSignal_.post();
}

void Engine::wake(bool armed) {
    {
        platform::MutexLock lock(lock_);
        wakeArmed_ = armed;
    }
    if (armed) {
        rxSignal_.post();
    }
}

// ---- receive ------------------------------------------------------------------------------

void Engine::push(Channel &channel, const Message &message) {
    if (channel.received.size() >= MAX_RX_MESSAGES) {
        channel.overflow = true;
        return;
    }
    channel.received.push_back(message);
    rxSignal_.post();
}

bool Engine::passes(const Channel &channel, const std::vector<unsigned char> &data) const {
    bool pass = false;
    for (size_t f = 0; f < channel.filters.size(); ++f) {
        const Filter &filter = channel.filters[f];
        bool match = data.size() >= filter.mask.size();
        for (size_t i = 0; match && i < filter.mask.size(); ++i) {
            match = ((data[i] ^ filter.pattern[i]) & filter.mask[i]) == 0;
        }
        if (!match) {
            continue;
        }
        if (filter.type == BLOCK_FILTER) {
            return false;
        }
        pass = true;
    }
    return pass;
}

void Engine::deliverRaw(Channel &channel, const opcom::RxFrame &frame) {
    Message message;
    message.protocol = CAN;
    message.timestamp = frame.timestampUs;
    putId(message.data, frame.id);
    message.data.insert(message.data.end(), frame.data, frame.data + frame.length);
    message.extraIndex = static_cast<J2534_ULONG>(message.data.size());
    if (passes(channel, message.data)) {
        push(channel, message);
    }
}

void Engine::onFrame(const opcom::RxFrame &frame) {
    platform::MutexLock lock(lock_);
    Channel *can = physical();
    if (!can) {
        ++dropped_;
        return;
    }
    deliverRaw(*can, frame);

    uint32_t now = platform::milliseconds();
    isotp::Frame iso;
    iso.length = frame.length;
    std::copy(frame.data, frame.data + frame.length, iso.data);
    for (std::map<J2534_ULONG, Channel>::iterator it = channels_.begin(); it != channels_.end(); ++it) {
        Channel &channel = it->second;
        if (channel.protocol != ISO15765_LOGICAL || channel.localId != frame.id) {
            continue;
        }
        unsigned offset = channel.addressing.offset();
        if (iso.length > offset && (iso.data[offset] & 0xF0) == 0x30) {
            if (channel.transmitter.onFlowControl(iso, now)) {
                work_.post();
            }
            continue;
        }
        bool pad = (channel.remoteFlags & ISO15765_FRAME_PAD) != 0;
        isotp::ReceiveResult result;
        channel.receiver.onFrame(channel.addressing, channel.params, pad, iso, now, result);
        if (!result.consumed) {
            continue;
        }
        std::vector<unsigned char> prefix;
        putId(prefix, channel.localId);
        if (channel.addressing.extended) {
            prefix.push_back(channel.addressing.localExtension);
        }
        if (result.startOfMessage) {
            Message start;
            start.protocol = ISO15765_LOGICAL;
            start.rxStatus = START_OF_MESSAGE;
            start.timestamp = frame.timestampUs;
            start.data = prefix;
            push(channel, start);
        }
        if (result.complete) {
            Message done;
            done.protocol = ISO15765_LOGICAL;
            done.timestamp = frame.timestampUs;
            done.data = prefix;
            done.data.insert(done.data.end(), result.message.begin(), result.message.end());
            done.extraIndex = static_cast<J2534_ULONG>(done.data.size());
            push(channel, done);
        }
        // A passive tool must not talk on the bus, and a flow control frame is a transmission.
        if (result.sendFlowControl && settings_.allowTransmit) {
            Out out;
            out.kind = OutIsoFlow;
            out.channel = channel.id;
            out.id = channel.remoteId;
            out.frame = result.flowControl;
            out_.push_back(out);
            work_.post();
        }
    }
}

// ---- connect ------------------------------------------------------------------------------

void Engine::stopReceiving() {
    // Best effort: the caller is leaving the bus whatever the answer is.
    opcom::Result result = session_.exec(opcom::canModeCommand(opcom::CAN_MODE_CONFIGURATION));
    diagnostics::traceStep("asked the CAN module for configuration mode to stop receiving: %s",
                           result == opcom::Ok ? "answered" : "no answer");
}

bool Engine::runSetup(const opcom::Bytes &command, std::string &detail) {
    opcom::Result result = session_.exec(command);
    if (result == opcom::Ok) {
        return true;
    }
    if (result == opcom::Silent && opcom::expectationFor(command).optional) {
        // Item C7: the simulator never answers a CAN mode request for normal or loopback mode.
        diagnostics::traceStep("no reply to command %02X %02X, which is accepted without one",
                               command[0],
                               command.size() > 1 ? command[1] : 0);
        return true;
    }
    detail = describeCommand(command, result == opcom::Rejected ? "rejected" : "no reply");
    return false;
}

J2534_LONG Engine::setupBus(opcom::Bus bus, std::string &detail, std::vector<unsigned> &filterIds, bool &filterAll,
                            bool &filtered) {
    // The adapter's mode cannot be read back, so the whole bus setup is sent on every connect.
    std::vector<opcom::Bytes> setup = opcom::busSetup(bus);
    for (size_t i = 0; i < setup.size(); ++i) {
        if (!runSetup(setup[i], detail)) {
            return ERR_FAILED;
        }
    }
    // The hardware filter, in this order: HwFilterIds=all, the user's list, and for HS-CAN the initial filter, so a connect
    // never leaves the adapter in its power-on state (masks and filters unknown) on the bus that can overload it. The other
    // buses are left as they were unless the user listed IDs. 82 02 enters configuration mode, the two masks and six filters
    // follow, 82 01 returns to normal.
    std::vector<opcom::Bytes> filter;
    filterIds.clear();
    filterAll = false;
    filtered = true;
    if (settings_.hardwareFilterAll) {
        filter = opcom::acceptAllFilterSequence();
        filterAll = true;
        diagnostics::traceStep("hardware filter: HwFilterIds=all, every ID passes; the adapter handles about %u frames per "
                               "second (docs/opcom-protocol.md, Hardware limit)",
                               opcom::RX_RATE_LIMIT_PER_SECOND);
    } else if (!settings_.hardwareFilterIds.empty()) {
        filterIds = settings_.hardwareFilterIds;
        filter = opcom::hardwareFilterSequence(filterIds);
    } else if (bus == opcom::BusHighSpeed) {
        filterIds = opcom::defaultHighSpeedFilterIds();
        filter = opcom::hardwareFilterSequence(filterIds);
        diagnostics::traceStep("hardware filter: HS-CAN initial filter 7E8 to 7ED; set HwFilterIds to receive other IDs, or "
                               "HwFilterIds=all for every ID");
    } else {
        filtered = false;
    }
    if (filter.empty()) {
        // No filter sequence ends in 82 01, and the last disconnect left the module in configuration mode (stopReceiving),
        // so a bus that is set up without filters would receive nothing.
        filter.push_back(opcom::canModeCommand(opcom::CAN_MODE_NORMAL));
    }
    for (size_t i = 0; i < filter.size(); ++i) {
        if (!runSetup(filter[i], detail)) {
            return ERR_FAILED;
        }
    }
    return STATUS_NOERROR;
}

J2534_LONG Engine::connect(J2534_ULONG protocol,
                           J2534_ULONG flags,
                           J2534_ULONG baud,
                           const std::vector<J2534_ULONG> &pins,
                           J2534_ULONG &channel,
                           std::string &detail) {
    if (protocol != CAN) {
        detail = "only the CAN protocol is supported";
        return ERR_PROTOCOL_ID_NOT_SUPPORTED;
    }
    // CAN_ID_BOTH is accepted because the cable sends and receives 11-bit IDs only, so the flag changes nothing on the
    // bus. 29-bit transmit stays refused in validateRaw whatever the flag. Every other flag is refused.
    if (flags & ~CAN_ID_BOTH) {
        detail = "only CAN_ID_BOTH is accepted (the cable is 11-bit only)";
        return ERR_FLAG_NOT_SUPPORTED;
    }
    // The pins pick the bus: 6 and 14 HS-CAN, 3 and 11 MS-CAN, 1 single-wire CAN. A list that mixes
    // buses is refused rather than guessed at.
    if (pins.empty()) {
        return ERR_PIN_NOT_SUPPORTED;
    }
    bool high = true, medium = true, single = true;
    for (size_t i = 0; i < pins.size(); ++i) {
        high = high && (pins[i] == 6 || pins[i] == 14);
        medium = medium && (pins[i] == 3 || pins[i] == 11);
        single = single && pins[i] == 1;
    }
    opcom::Bus bus;
    if (high) {
        bus = opcom::BusHighSpeed;
    } else if (medium) {
        bus = opcom::BusMediumSpeed;
    } else if (single) {
        bus = opcom::BusSingleWire;
    } else {
        detail = "the pins must be 6 and 14 (HS-CAN), 3 and 11 (MS-CAN) or 1 (single-wire CAN)";
        return ERR_PIN_NOT_SUPPORTED;
    }
    if (baud != opcom::busDataRate(bus)) {
        char text[64];
        platform::format(text, sizeof(text), "%s runs at %u baud", opcom::busName(bus), opcom::busDataRate(bus));
        detail = text;
        return ERR_BAUDRATE_NOT_SUPPORTED;
    }
    {
        platform::MutexLock lock(lock_);
        if (faulted_ || !running_) {
            return ERR_DEVICE_NOT_CONNECTED;
        }
        if (physical()) {
            detail = "the CAN bus is already in use by another channel";
            return ERR_RESOURCE_CONFLICT;
        }
    }
    // Not under lock_: the replies come in on the reader thread, which delivers frames through it.
    std::vector<unsigned> filterIds;
    bool filterAll = false;
    bool filtered = false;
    J2534_LONG status = setupBus(bus, detail, filterIds, filterAll, filtered);
    if (status) {
        return status;
    }
    platform::MutexLock lock(lock_);
    if (physical()) {
        return ERR_RESOURCE_CONFLICT;
    }
    Channel created;
    created.id = newId();
    created.protocol = CAN;
    created.flags = flags;
    created.bus = bus;
    created.hardwareIds = filterIds;
    created.hardwareAll = filterAll;
    created.hardwareFilter = filtered;
    created.dataRate = opcom::busDataRate(bus);
    created.config[DATA_RATE] = created.dataRate;
    created.config[ECHO_PHYSICAL_CHANNEL_TX] = 0;
    channels_[created.id] = created;
    channel = created.id;
    return STATUS_NOERROR;
}

void Engine::applyIsoParams(Channel &channel) {
    isotp::Params &p = channel.params;
    std::map<J2534_ULONG, J2534_ULONG> &c = channel.config;
    p.blockSize = c[ISO15765_BS];
    p.stMin = c[ISO15765_STMIN];
    p.blockSizeTx = c[BS_TX];
    p.stMinTx = c[STMIN_TX];
    p.waitLimit = c[ISO15765_WAIT_LIMIT];
    p.padValue = c[ISO15765_PAD_VALUE];
    p.nBsMs = std::max<J2534_ULONG>(1, c[N_BS_MAX] / 1000);
    p.nCrMs = std::max<J2534_ULONG>(1, c[N_CR_MAX] / 1000);
}

J2534_LONG Engine::logicalConnect(J2534_ULONG parent,
                                  J2534_ULONG protocol,
                                  J2534_ULONG flags,
                                  const ISO15765_CHANNEL_DESCRIPTOR &descriptor,
                                  bool legacy,
                                  J2534_ULONG &channel) {
    platform::MutexLock lock(lock_);
    if (faulted_ || !running_) {
        return ERR_DEVICE_NOT_CONNECTED;
    }
    Channel *base = find(parent);
    if (!base) {
        return ERR_INVALID_CHANNEL_ID;
    }
    if (base->protocol != CAN || base->parent || protocol != ISO15765_LOGICAL) {
        return ERR_LOG_CHAN_NOT_ALLOWED;
    }
    if (flags) {
        return ERR_FLAG_NOT_SUPPORTED;
    }
    const J2534_ULONG known = ISO15765_ADDR_TYPE | ISO15765_FRAME_PAD;
    if ((descriptor.LocalTxFlags & ~known) || (descriptor.RemoteTxFlags & ~known)) {
        return ERR_FLAG_NOT_SUPPORTED;
    }
    bool extended = (descriptor.RemoteTxFlags & ISO15765_ADDR_TYPE) != 0;
    if (extended != ((descriptor.LocalTxFlags & ISO15765_ADDR_TYPE) != 0)) {
        return ERR_INVALID_CHANNEL_DESCRIPTOR;
    }
    uint32_t local = idOf(descriptor.LocalAddress);
    uint32_t remote = idOf(descriptor.RemoteAddress);
    if (local > 0x7FF || remote > 0x7FF) {
        return ERR_INVALID_CHANNEL_DESCRIPTOR;
    }
    for (std::map<J2534_ULONG, Channel>::iterator it = channels_.begin(); it != channels_.end(); ++it) {
        const Channel &other = it->second;
        if (other.protocol == ISO15765_LOGICAL && other.parent == parent && other.localId == local &&
            (!extended || other.addressing.localExtension == descriptor.LocalAddress[4])) {
            return ERR_NOT_UNIQUE;
        }
    }
    if (base->hardwareFilter && !base->hardwareAll) {
        warnIfNotInHardwareFilter(base->hardwareIds, remote, "ISO 15765 response");
    }
    Channel created;
    created.id = newId();
    created.protocol = ISO15765_LOGICAL;
    created.parent = parent;
    created.localId = local;
    created.remoteId = remote;
    created.remoteFlags = descriptor.RemoteTxFlags;
    created.legacy = legacy;
    created.addressing.extended = extended;
    if (extended) {
        created.addressing.localExtension = descriptor.LocalAddress[4];
        created.addressing.remoteExtension = descriptor.RemoteAddress[4];
    }
    std::map<J2534_ULONG, J2534_ULONG> &c = created.config;
    c[ISO15765_BS] = 0;
    c[ISO15765_STMIN] = 0;
    c[BS_TX] = 0xFFFF;
    c[STMIN_TX] = 0xFFFF;
    c[ISO15765_WAIT_LIMIT] = 0;
    c[ISO15765_PAD_VALUE] = 0;
    c[N_BR_MIN] = 0;
    c[N_AS_MAX] = 25000;
    c[N_AR_MAX] = 25000;
    c[N_BS_MAX] = 1000000;
    c[N_CR_MAX] = 1000000;
    c[N_CS_MIN] = 0;
    applyIsoParams(created);
    channels_[created.id] = created;
    channel = created.id;
    return STATUS_NOERROR;
}

J2534_LONG Engine::disconnect(J2534_ULONG id, bool logical) {
    {
        platform::MutexLock lock(lock_);
        Channel *channel = find(id);
        if (!channel) {
            return ERR_INVALID_CHANNEL_ID;
        }
        if ((channel->parent != 0) != logical) {
            return ERR_INVALID_CHANNEL_ID;
        }
        for (std::map<J2534_ULONG, Channel>::iterator it = channels_.begin(); it != channels_.end();) {
            if (it->first == id || it->second.parent == id) {
                channels_.erase(it++);
            } else {
                ++it;
            }
        }
        for (std::deque<Out>::iterator it = out_.begin(); it != out_.end();) {
            if (!find(it->channel)) {
                it = out_.erase(it);
            } else {
                ++it;
            }
        }
    }
    // The bus setup stays in the adapter until the next connect re-sends it, but reception must not: once the
    // physical channel is gone, nothing reads the frames.
    if (!logical) {
        stopReceiving();
    }
    return STATUS_NOERROR;
}

J2534_LONG Engine::describe(J2534_ULONG id, J2534_ULONG &protocol, J2534_ULONG &parent) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    protocol = channel->protocol;
    parent = channel->parent;
    return STATUS_NOERROR;
}

// ---- read, select -------------------------------------------------------------------------

J2534_LONG Engine::read(J2534_ULONG id, std::vector<Message> &out, J2534_ULONG max, J2534_ULONG timeoutMs) {
    uint32_t deadline = platform::milliseconds() + timeoutMs;
    bool woken = false;
    bool overflow = false;
    for (;;) {
        {
            platform::MutexLock lock(lock_);
            Channel *channel = find(id);
            if (!channel) {
                return ERR_INVALID_CHANNEL_ID;
            }
            while (!channel->received.empty() && out.size() < max) {
                out.push_back(channel->received.front());
                channel->received.pop_front();
            }
            if (channel->overflow && channel->received.empty()) {
                channel->overflow = false;
                overflow = true;
            }
            if (out.size() >= max || overflow || !timeoutMs) {
                break;
            }
            if (faulted_) {
                break;
            }
            if (wakeArmed_) {
                woken = true;
                break;
            }
        }
        uint32_t left = platform::timeLeft(deadline);
        if (!left) {
            break;
        }
        rxSignal_.waitFor(left);
    }
    (void)woken;
    if (overflow) {
        return ERR_BUFFER_OVERFLOW;
    }
    if (out.size() >= max) {
        return STATUS_NOERROR;
    }
    {
        platform::MutexLock lock(lock_);
        if (out.empty() && faulted_) {
            return ERR_DEVICE_NOT_CONNECTED;
        }
    }
    if (out.empty()) {
        return ERR_BUFFER_EMPTY;
    }
    return timeoutMs ? ERR_TIMEOUT : STATUS_NOERROR;
}

void Engine::restore(J2534_ULONG id, const std::vector<Message> &taken, size_t from) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return;
    }
    for (size_t i = taken.size(); i > from; --i) {
        channel->received.push_front(taken[i - 1]);
    }
}

J2534_LONG Engine::select(std::vector<J2534_ULONG> &ids, J2534_ULONG threshold, J2534_ULONG timeoutMs) {
    uint32_t deadline = platform::milliseconds() + timeoutMs;
    std::vector<J2534_ULONG> readable;
    for (;;) {
        {
            platform::MutexLock lock(lock_);
            readable.clear();
            for (size_t i = 0; i < ids.size(); ++i) {
                Channel *channel = find(ids[i]);
                if (!channel) {
                    return ERR_INVALID_CHANNEL_ID;
                }
                if (!channel->received.empty() || channel->overflow) {
                    readable.push_back(ids[i]);
                }
            }
            if (readable.size() >= threshold && !readable.empty()) {
                break;
            }
            if (!timeoutMs || faulted_ || wakeArmed_) {
                break;
            }
        }
        uint32_t left = platform::timeLeft(deadline);
        if (!left) {
            break;
        }
        rxSignal_.waitFor(left);
    }
    bool enough = readable.size() >= threshold;
    ids = readable;
    if (readable.empty()) {
        return ERR_BUFFER_EMPTY;
    }
    if (timeoutMs && !enough) {
        return ERR_TIMEOUT;
    }
    return STATUS_NOERROR;
}

// ---- transmit -----------------------------------------------------------------------------

J2534_LONG Engine::validateRaw(const Channel &channel, const Message &message) const {
    (void)channel;
    if (message.protocol != CAN) {
        return ERR_MSG_PROTOCOL_ID;
    }
    if (message.txFlags & CAN_29BIT_ID) {
        return ERR_FLAG_NOT_SUPPORTED;
    }
    if (message.txFlags) {
        return ERR_INVALID_MSG;
    }
    if (message.data.size() < 4 || message.data.size() > 12) {
        return ERR_INVALID_MSG;
    }
    if (idOf(&message.data[0]) > 0x7FF) {
        return ERR_INVALID_MSG;
    }
    return STATUS_NOERROR;
}

J2534_LONG Engine::validateIso(const Channel &channel, const Message &message) const {
    if (message.protocol != ISO15765_LOGICAL) {
        return ERR_MSG_PROTOCOL_ID;
    }
    if (message.txFlags & CAN_29BIT_ID) {
        return ERR_FLAG_NOT_SUPPORTED;
    }
    if (message.txFlags & ~(ISO15765_FRAME_PAD | ISO15765_ADDR_TYPE)) {
        return ERR_INVALID_MSG;
    }
    bool extended = channel.addressing.extended;
    if (((message.txFlags & ISO15765_ADDR_TYPE) != 0) != extended) {
        return ERR_INVALID_MSG;
    }
    size_t header = extended ? 5 : 4;
    if (message.data.size() <= header || message.data.size() - header > isotp::MAX_MESSAGE) {
        return ERR_INVALID_MSG;
    }
    if (idOf(&message.data[0]) != channel.remoteId ||
        (extended && message.data[4] != channel.addressing.remoteExtension)) {
        return ERR_INVALID_MSG;
    }
    return STATUS_NOERROR;
}

J2534_LONG Engine::queue(J2534_ULONG id, const Message &message, std::string &detail) {
    platform::MutexLock lock(lock_);
    if (faulted_ || !running_) {
        return ERR_DEVICE_NOT_CONNECTED;
    }
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    if (!transmitAllowed(detail)) {
        return ERR_MSG_NOT_ALLOWED;
    }
    if (channel->protocol == CAN) {
        J2534_LONG status = validateRaw(*channel, message);
        if (status) {
            return status;
        }
        if (out_.size() >= MAX_OUT_FRAMES) {
            return ERR_BUFFER_FULL;
        }
        Out out;
        out.kind = OutRaw;
        out.channel = id;
        out.id = idOf(&message.data[0]);
        out.frame.length = static_cast<unsigned>(message.data.size() - 4);
        std::copy(message.data.begin() + 4, message.data.end(), out.frame.data);
        out.message = message;
        out_.push_back(out);
    } else {
        J2534_LONG status = validateIso(*channel, message);
        if (status) {
            return status;
        }
        if (channel->sendQueue.size() >= MAX_ISO_QUEUE) {
            return ERR_BUFFER_FULL;
        }
        channel->sendQueue.push_back(message);
    }
    work_.post();
    return STATUS_NOERROR;
}

void Engine::finishIsoIfDone(Channel &channel, uint32_t now) {
    isotp::Transmitter::State state = channel.transmitter.state();
    if (state == isotp::Transmitter::Done || state == isotp::Transmitter::Failed) {
        finishIsoTransmit(channel, now);
    }
}

void Engine::finishIsoTransmit(Channel &channel, uint32_t now) {
    (void)now;
    bool failed = channel.transmitter.state() == isotp::Transmitter::Failed;
    if (channel.sending.handle) {
        Message note;
        note.protocol = ISO15765_LOGICAL;
        note.rxStatus = failed ? TX_FAILED : TX_INDICATION_SUCCESS;
        note.handle = channel.sending.handle;
        note.timestamp = platform::microseconds();
        size_t header = channel.addressing.extended ? 5 : 4;
        note.data.assign(channel.sending.data.begin(), channel.sending.data.begin() + header);
        note.extraIndex = static_cast<J2534_ULONG>(note.data.size());
        push(channel, note);
    }
    channel.transmitter.reset();
}

bool Engine::service(uint32_t now, uint32_t &when) {
    bool have = false;
    uint32_t best = 0;
    for (std::map<J2534_ULONG, Channel>::iterator it = channels_.begin(); it != channels_.end(); ++it) {
        Channel &channel = it->second;
        uint32_t t;
        if (channel.protocol == ISO15765_LOGICAL) {
            channel.receiver.poll(now);
            channel.transmitter.poll(now);
            finishIsoIfDone(channel, now);
            if (channel.transmitter.state() == isotp::Transmitter::Idle && !channel.sendQueue.empty()) {
                channel.sending = channel.sendQueue.front();
                channel.sendQueue.pop_front();
                size_t header = channel.addressing.extended ? 5 : 4;
                std::vector<unsigned char> payload(channel.sending.data.begin() + header,
                                                   channel.sending.data.end());
                bool pad = (channel.sending.txFlags & ISO15765_FRAME_PAD) ||
                           (channel.remoteFlags & ISO15765_FRAME_PAD);
                if (!channel.transmitter.begin(channel.addressing, channel.params, payload, pad, now)) {
                    channel.transmitter.reset();
                }
            }
            isotp::Frame frame;
            if (channel.transmitter.frameDue(now) && channel.transmitter.nextFrame(frame, now)) {
                Out out;
                out.kind = OutIsoData;
                out.channel = channel.id;
                out.id = channel.remoteId;
                out.frame = frame;
                out_.push_back(out);
            }
            if (channel.receiver.deadline(t) && (!have || static_cast<int32_t>(t - best) < 0)) {
                best = t;
                have = true;
            }
            if (channel.transmitter.deadline(t) && (!have || static_cast<int32_t>(t - best) < 0)) {
                best = t;
                have = true;
            }
        } else {
            for (size_t i = 0; i < channel.periodic.size(); ++i) {
                Periodic &periodic = channel.periodic[i];
                if (periodic.inFlight) {
                    continue;
                }
                if (isotp::expired(now, periodic.next)) {
                    Out out;
                    out.kind = OutPeriodic;
                    out.channel = channel.id;
                    out.object = periodic.id;
                    out.id = idOf(&periodic.message.data[0]);
                    out.frame.length = static_cast<unsigned>(periodic.message.data.size() - 4);
                    std::copy(periodic.message.data.begin() + 4, periodic.message.data.end(), out.frame.data);
                    out_.push_back(out);
                    periodic.inFlight = true;
                    periodic.next = now + periodic.interval;
                } else if (!have || static_cast<int32_t>(periodic.next - best) < 0) {
                    best = periodic.next;
                    have = true;
                }
            }
        }
    }
    when = best;
    return have;
}

void Engine::Sent::onReply(opcom::Result result) {
    platform::MutexLock lock(engine_.lock_);
    engine_.completeOut(out_, result == opcom::Ok, platform::milliseconds());
}

void Engine::completeOut(const Out &out, bool delivered, uint32_t now) {
    Channel *channel = find(out.channel);
    if (!channel) {
        return;
    }
    switch (out.kind) {
    case OutRaw: {
        if (delivered && channel->config[ECHO_PHYSICAL_CHANNEL_TX]) {
            Message echo = out.message;
            echo.rxStatus = TX_MSG_TYPE;
            echo.timestamp = platform::microseconds();
            echo.extraIndex = static_cast<J2534_ULONG>(echo.data.size());
            push(*channel, echo);
        }
        if (out.message.handle) {
            Message note;
            note.protocol = CAN;
            note.rxStatus = delivered ? TX_INDICATION_SUCCESS : TX_FAILED;
            note.handle = out.message.handle;
            note.timestamp = platform::microseconds();
            note.data.assign(out.message.data.begin(), out.message.data.begin() + 4);
            note.extraIndex = static_cast<J2534_ULONG>(note.data.size());
            push(*channel, note);
        }
        break;
    }
    case OutPeriodic:
        for (size_t i = 0; i < channel->periodic.size(); ++i) {
            if (channel->periodic[i].id == out.object) {
                channel->periodic[i].inFlight = false;
            }
        }
        break;
    case OutIsoData:
        channel->transmitter.frameSent(delivered, now);
        // The confirmation is queued here, not on the next scheduler pass, so a reply read behind the
        // adapter's acknowledgement cannot get ahead of it.
        finishIsoIfDone(*channel, now);
        break;
    case OutIsoFlow:
        break;
    }
}

void Engine::schedulerEntry(void *self) {
    static_cast<Engine *>(self)->schedulerLoop();
}

void Engine::schedulerLoop() {
    for (;;) {
        Out out;
        bool have = false;
        bool timed = false;
        uint32_t when = 0;
        uint32_t now = platform::milliseconds();
        {
            platform::MutexLock lock(lock_);
            if (!running_) {
                return;
            }
            timed = service(now, when);
            if (!out_.empty()) {
                out = out_.front();
                out_.pop_front();
                have = true;
            }
        }
        if (have) {
            Sent sent(*this, out);
            opcom::Result result = alive() ? session_.transmit(out.id, out.frame.data, out.frame.length, &sent)
                                           : opcom::Failed;
            // On Ok or Rejected the reader thread has already completed the frame, in wire order with
            // whatever arrived behind the acknowledgement. Any other result gets no hook.
            if (result != opcom::Ok && result != opcom::Rejected) {
                {
                    platform::MutexLock lock(lock_);
                    completeOut(out, false, platform::milliseconds());
                }
                if (result == opcom::Silent) {
                    adapterAnswers();
                }
            }
            continue;
        }
        watchdog();
        uint32_t wait = SCHEDULER_SLICE_MS;
        if (timed) {
            int32_t delta = static_cast<int32_t>(when - platform::milliseconds());
            wait = delta <= 0 ? 0 : std::min<uint32_t>(static_cast<uint32_t>(delta), SCHEDULER_SLICE_MS);
        }
        work_.waitFor(wait);
    }
}

// ---- filters, periodic, config --------------------------------------------------------------

J2534_LONG Engine::startFilter(J2534_ULONG id,
                               J2534_ULONG type,
                               const Message &mask,
                               const Message &pattern,
                               J2534_ULONG &filter) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    if (channel->protocol != CAN) {
        return ERR_NOT_SUPPORTED;
    }
    if (type != PASS_FILTER && type != BLOCK_FILTER) {
        return ERR_FILTER_TYPE_NOT_SUPPORTED;
    }
    if (type == PASS_FILTER && channel->hardwareFilter && !channel->hardwareAll && mask.data.size() >= 4) {
        if ((idOf(mask) & 0x7FF) == 0x7FF) {
            warnIfNotInHardwareFilter(channel->hardwareIds, idOf(pattern), "pass filter for");
        } else {
            diagnostics::traceStep("pass filter with mask %08X can accept IDs the adapter's hardware filter does not pass; "
                                   "only the filter's own IDs arrive",
                                   static_cast<unsigned>(idOf(mask)));
        }
    }
    if (mask.txFlags || pattern.txFlags) {
        return ERR_FLAG_NOT_SUPPORTED;
    }
    if (mask.data.empty() || mask.data.size() > 12 || mask.data.size() != pattern.data.size()) {
        return ERR_INVALID_MSG;
    }
    if (channel->filters.size() >= MAX_FILTERS) {
        return ERR_EXCEEDED_LIMIT;
    }
    Filter created;
    created.id = newId();
    created.type = type;
    created.mask = mask.data;
    created.pattern = pattern.data;
    channel->filters.push_back(created);
    filter = created.id;
    return STATUS_NOERROR;
}

J2534_LONG Engine::stopFilter(J2534_ULONG id, J2534_ULONG filter) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    for (std::vector<Filter>::iterator it = channel->filters.begin(); it != channel->filters.end(); ++it) {
        if (it->id == filter) {
            channel->filters.erase(it);
            return STATUS_NOERROR;
        }
    }
    return ERR_INVALID_FILTER_ID;
}

J2534_LONG Engine::startPeriodic(J2534_ULONG id,
                                 const Message &message,
                                 J2534_ULONG interval,
                                 J2534_ULONG &periodicId,
                                 std::string &detail) {
    platform::MutexLock lock(lock_);
    if (faulted_ || !running_) {
        return ERR_DEVICE_NOT_CONNECTED;
    }
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    if (channel->protocol != CAN) {
        return ERR_NOT_SUPPORTED;
    }
    if (!transmitAllowed(detail)) {
        return ERR_MSG_NOT_ALLOWED;
    }
    J2534_LONG status = validateRaw(*channel, message);
    if (status) {
        return status;
    }
    if (interval < 5 || interval > 65000) {
        return ERR_TIME_INTERVAL_NOT_SUPPORTED;
    }
    if (channel->periodic.size() >= MAX_PERIODIC) {
        return ERR_EXCEEDED_LIMIT;
    }
    Periodic created;
    created.id = newId();
    created.message = message;
    created.interval = interval;
    created.next = platform::milliseconds();
    created.inFlight = false;
    channel->periodic.push_back(created);
    periodicId = created.id;
    work_.post();
    return STATUS_NOERROR;
}

J2534_LONG Engine::stopPeriodic(J2534_ULONG id, J2534_ULONG periodicId) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    for (std::vector<Periodic>::iterator it = channel->periodic.begin(); it != channel->periodic.end(); ++it) {
        if (it->id == periodicId) {
            channel->periodic.erase(it);
            return STATUS_NOERROR;
        }
    }
    return ERR_INVALID_MSG_ID;
}

static bool validStMin(J2534_ULONG value) {
    return value <= 0x7F || (value >= 0xF1 && value <= 0xF9);
}

// Returns true when the value is acceptable for the parameter on this channel.
static J2534_LONG checkConfig(J2534_ULONG dataRate, bool logical, J2534_ULONG parameter, J2534_ULONG value) {
    if (!logical) {
        if (parameter == DATA_RATE) {
            return value == dataRate ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
        }
        if (parameter == ECHO_PHYSICAL_CHANNEL_TX) {
            return value <= 1 ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
        }
        return ERR_IOCTL_PARAM_ID_NOT_SUPPORTED;
    }
    switch (parameter) {
    case ISO15765_BS:
    case ISO15765_WAIT_LIMIT:
    case ISO15765_PAD_VALUE:
        return value <= 0xFF ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
    case ISO15765_STMIN:
        return validStMin(value) ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
    case BS_TX:
        return value <= 0xFF || value == 0xFFFF ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
    case STMIN_TX:
        return validStMin(value) || value == 0xFFFF ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
    case N_BS_MAX:
    case N_CR_MAX:
        return value ? STATUS_NOERROR : ERR_IOCTL_VALUE_NOT_SUPPORTED;
    case N_BR_MIN:
    case N_AS_MAX:
    case N_AR_MAX:
    case N_CS_MIN:
        // Stored and read back; the host does not time to this resolution.
        return STATUS_NOERROR;
    default:
        return ERR_IOCTL_PARAM_ID_NOT_SUPPORTED;
    }
}

J2534_LONG Engine::getConfig(J2534_ULONG id, J2534_ULONG parameter, J2534_ULONG &value) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    std::map<J2534_ULONG, J2534_ULONG>::iterator found = channel->config.find(parameter);
    if (found == channel->config.end()) {
        return ERR_IOCTL_PARAM_ID_NOT_SUPPORTED;
    }
    value = found->second;
    return STATUS_NOERROR;
}

J2534_LONG Engine::setConfig(J2534_ULONG id, J2534_ULONG parameter, J2534_ULONG value) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    J2534_LONG status = checkConfig(channel->dataRate, channel->protocol == ISO15765_LOGICAL, parameter, value);
    if (status) {
        return status;
    }
    channel->config[parameter] = value;
    if (channel->protocol == ISO15765_LOGICAL) {
        applyIsoParams(*channel);
    }
    return STATUS_NOERROR;
}

J2534_LONG Engine::clear(J2534_ULONG id, J2534_ULONG operation) {
    platform::MutexLock lock(lock_);
    Channel *channel = find(id);
    if (!channel) {
        return ERR_INVALID_CHANNEL_ID;
    }
    bool logical = channel->protocol == ISO15765_LOGICAL;
    switch (operation) {
    case CLEAR_TX_QUEUE:
        for (std::deque<Out>::iterator it = out_.begin(); it != out_.end();) {
            if (it->channel == id && it->kind == OutRaw) {
                it = out_.erase(it);
            } else {
                ++it;
            }
        }
        channel->sendQueue.clear();
        return STATUS_NOERROR;
    case CLEAR_RX_QUEUE:
        channel->received.clear();
        channel->overflow = false;
        return STATUS_NOERROR;
    case CLEAR_PERIODIC_MSGS:
        if (logical) {
            return ERR_IOCTL_ID_NOT_SUPPORTED;
        }
        channel->periodic.clear();
        return STATUS_NOERROR;
    case CLEAR_MSG_FILTERS:
        if (logical) {
            return ERR_IOCTL_ID_NOT_SUPPORTED;
        }
        channel->filters.clear();
        return STATUS_NOERROR;
    case BUS_ON:
        // The bus is live from connect; there is nothing to switch.
        return STATUS_NOERROR;
    default:
        return ERR_IOCTL_ID_NOT_SUPPORTED;
    }
}

} // namespace host
