// SPDX-License-Identifier: GPL-3.0-only
#include "../include/j2534.h"
#include "../common/api_trace.h"
#include "engine.h"
#include "version.h"
#include <algorithm>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <stdio.h>
#include <string.h>

namespace host {

// Longest ISO 15765 message the engine takes (4095 bytes) plus its five-byte address.
static const J2534_ULONG MAX_MESSAGE_BYTES = 4100;
static const J2534_ULONG ISO15765_PARAMETER = 0x00000007UL; // GET_DEVICE_INFO id of the 04.04 header

struct Device {
    Settings settings;
    opcom::StreamPort port;
    Engine engine;
    J2534_ULONG id;
    bool disconnected;
    platform::Lease lease;

    explicit Device(const Settings &loaded)
        : settings(loaded),
          port(loaded.replyTimeout, loaded.byteGapUs),
          engine(port, settings),
          id(0),
          disconnected(false) {
    }
};

static Device *device;
// wakeWaits() runs on another thread while an API call may be closing the device.
static platform::Mutex wakeLock;
static Engine *wakeTarget;
static bool wakeRequested;
static J2534_ULONG nextHandle = 0x100;
static SDEVICE scannedDevice;
static bool scanFound;
static bool scanConsumed;
static std::atomic<bool> apiBusy(false);
static char lastError[80] = "No error";
static char detail[80];

bool enterApi() {
    if (apiBusy.exchange(true)) {
        return false;
    }
    detail[0] = 0;
    return true;
}

void leaveApi() {
    apiBusy.store(false);
}

J2534_LONG finishApi(J2534_LONG status, const char *message) {
    if (message) {
        platform::copyText(detail, sizeof(detail), message);
    }
    if (status == STATUS_NOERROR) {
        platform::copyText(lastError, sizeof(lastError), "No error");
    } else if (detail[0]) {
        platform::format(lastError, sizeof(lastError), "0x%02" J2534_PRIX ": %s", status, detail);
    } else {
        platform::format(lastError, sizeof(lastError), "J2534 error 0x%02" J2534_PRIX, status);
    }
    return status;
}

void wakeWaits(bool armed) {
    platform::MutexLock lock(wakeLock);
    wakeRequested = armed;
    if (wakeTarget) {
        wakeTarget->wake(armed);
    }
}

static J2534_ULONG newHandle() {
    ++nextHandle;
    if (!nextHandle) {
        ++nextHandle;
    }
    return nextHandle;
}

static bool acquireLease(Device &candidate) {
    char port[16];
    platform::format(port, sizeof(port), "%u", candidate.settings.port);
    std::string endpoint = candidate.settings.transport == "tcp"
                               ? candidate.settings.host + ":" + port
                           : candidate.settings.transport == "d2xx"
                               ? "d2xx:" + candidate.settings.d2xxSerial
                           : candidate.settings.transport == "winusb"
                               ? "winusb:" + candidate.settings.d2xxSerial
                               : candidate.settings.com;
    return candidate.lease.acquire(endpoint);
}

static void closeDevice() {
    {
        platform::MutexLock lock(wakeLock);
        wakeTarget = NULL;
    }
    delete device;
    device = NULL;
}

static void remember(const std::string &text);

static J2534_LONG checkDevice() {
    if (!device) {
        return ERR_DEVICE_NOT_OPEN;
    }
    if (device->disconnected) {
        return ERR_DEVICE_NOT_CONNECTED;
    }
    if (!device->engine.alive()) {
        // A lost cable ends the session. Nothing is resent: a replayed frame is a second command
        // on the vehicle bus.
        std::string why = device->engine.faultMessage();
        if (!why.empty()) {
            remember(why);
        }
        device->disconnected = true;
        device->engine.close();
        device->port.close();
        return ERR_DEVICE_NOT_CONNECTED;
    }
    return STATUS_NOERROR;
}

static J2534_LONG checkDevice(J2534_ULONG id) {
    J2534_LONG status = checkDevice();
    if (status) {
        return status;
    }
    return id == device->id ? STATUS_NOERROR : ERR_INVALID_DEVICE_ID;
}

// The engine owns channel ids, so a stale or foreign id fails in the engine call itself. This only
// reports the device state first.
static J2534_LONG checkChannel(J2534_ULONG id, J2534_ULONG &protocol) {
    J2534_LONG status = checkDevice();
    if (status) {
        return status;
    }
    J2534_ULONG parent;
    return device->engine.describe(id, protocol, parent);
}

static void remember(const std::string &text) {
    platform::copyText(detail, sizeof(detail), text.c_str());
}

J2534_LONG PassThruScanForDevices(J2534_ULONG *count) {
    if (!count) {
        return ERR_NULL_PARAMETER;
    }
    scanFound = false;
    scanConsumed = false;
    *count = 0;

    Settings settings;
    try {
        settings = loadSettings();
    } catch (const std::exception &) {
        // No configured device to enumerate; PassThruOpen reports the reason.
        return STATUS_NOERROR;
    }
    // A scan does not open the adapter. It would have to run the adapter's init commands, and the
    // adapter's mode cannot be read back, so a probe would change state for no reason.
    SDEVICE info = {};
    platform::copyText(info.DeviceName, sizeof(info.DeviceName), settings.name.c_str());
    info.DeviceConnectMedia = DEVICE_CONN_WIRED;
    info.DeviceSignalQuality = 0xffffffffUL;
    info.DeviceSignalStrength = 0xffffffffUL;
    info.DeviceConnectSpeed = 0;
    info.DeviceDLLFWStatus = DEVICE_DLL_FW_COMPATIBILTY_UNKNOWN;
    if (device) {
        info.DeviceAvailable = DEVICE_IN_USE;
    } else {
        Device candidate(settings);
        info.DeviceAvailable = acquireLease(candidate) ? DEVICE_AVAILABLE : DEVICE_IN_USE;
    }
    scannedDevice = info;
    scanFound = true;
    *count = 1;
    return STATUS_NOERROR;
}

J2534_LONG PassThruGetNextDevice(SDEVICE *output) {
    if (!output) {
        return ERR_NULL_PARAMETER;
    }
    if (!scanFound) {
        return ERR_BUFFER_EMPTY;
    }
    if (scanConsumed) {
        return ERR_EXCEEDED_LIMIT;
    }
    *output = scannedDevice;
    scanConsumed = true;
    return STATUS_NOERROR;
}

J2534_LONG PassThruOpen(const char *name, J2534_ULONG *id) {
    if (!name || !id) {
        return ERR_NULL_PARAMETER;
    }
    if (device) {
        return device->disconnected ? ERR_DEVICE_NOT_CONNECTED : ERR_DEVICE_IN_USE;
    }
    Settings settings;
    try {
        settings = loadSettings();
    } catch (const std::exception &error) {
        remember(error.what());
        return ERR_OPEN_FAILED;
    }
    std::string expected = "J2534-1:" + settings.name;
    if (strcmp(name, expected.c_str()) && strcmp(name, "J2534-1:")) {
        return ERR_OPEN_FAILED;
    }
    std::unique_ptr<Device> candidate(new Device(settings));
    try {
        if (!acquireLease(*candidate)) {
            diagnostics::traceStep("open refused: device lease held by another process");
            return ERR_DEVICE_IN_USE;
        }
        if (settings.transport == "tcp") {
            candidate->port.stream.openTcp(settings.host, settings.port, settings.replyTimeout);
        } else if (settings.transport == "d2xx") {
            candidate->port.stream.openD2xx(settings.d2xxSerial, settings.baud, settings.d2xxLatencyMs);
        } else if (settings.transport == "winusb") {
            candidate->port.stream.openWinUsb(settings.d2xxSerial, settings.baud, settings.d2xxLatencyMs);
        } else {
            candidate->port.stream.openCom(settings.com, settings.baud);
        }
    } catch (const std::exception &error) {
        remember(error.what());
        return ERR_DEVICE_NOT_CONNECTED;
    }
    std::string reason;
    J2534_LONG status = candidate->engine.open(reason);
    if (status) {
        remember(reason);
        diagnostics::traceStep("open failed: %s", reason.c_str());
        return status;
    }
    candidate->id = newHandle();
    device = candidate.release();
    {
        platform::MutexLock lock(wakeLock);
        wakeTarget = &device->engine;
        device->engine.wake(wakeRequested);
    }
    *id = device->id;
    return STATUS_NOERROR;
}

J2534_LONG PassThruClose(J2534_ULONG id) {
    if (!device) {
        return ERR_DEVICE_NOT_OPEN;
    }
    if (id != device->id) {
        return ERR_INVALID_DEVICE_ID;
    }
    {
        platform::MutexLock lock(wakeLock);
        wakeTarget = NULL;
    }
    device->engine.close();
    device->port.close();
    closeDevice();
    return STATUS_NOERROR;
}

J2534_LONG PassThruConnect(J2534_ULONG id,
                           J2534_ULONG protocol,
                           J2534_ULONG flags,
                           J2534_ULONG baud,
                           RESOURCE_STRUCT resources,
                           J2534_ULONG *channelId) {
    J2534_LONG status = checkDevice(id);
    if (status) {
        return status;
    }
    if (!channelId || !resources.ResourceListPtr) {
        return ERR_NULL_PARAMETER;
    }
    if (resources.NumOfResources > 2 || !resources.NumOfResources) {
        return ERR_RESOURCE_CONFLICT;
    }
    std::vector<J2534_ULONG> pins(resources.ResourceListPtr,
                                  resources.ResourceListPtr + resources.NumOfResources);
    std::string reason;
    status = device->engine.connect(protocol, flags, baud, pins, *channelId, reason);
    if (status && !reason.empty()) {
        remember(reason);
    }
    return status;
}

J2534_LONG PassThruLogicalConnect(J2534_ULONG physical,
                                  J2534_ULONG protocol,
                                  J2534_ULONG flags,
                                  void *descriptor,
                                  J2534_ULONG *channelId,
                                  bool legacyChannel) {
    J2534_ULONG parentProtocol;
    J2534_LONG status = checkChannel(physical, parentProtocol);
    if (status) {
        return status;
    }
    if (!descriptor || !channelId) {
        return ERR_NULL_PARAMETER;
    }
    return device->engine.logicalConnect(physical,
                                         protocol,
                                         flags,
                                         *static_cast<ISO15765_CHANNEL_DESCRIPTOR *>(descriptor),
                                         legacyChannel,
                                         *channelId);
}

static J2534_LONG disconnectChannel(J2534_ULONG id, bool logical) {
    J2534_LONG status = checkDevice();
    if (status) {
        return status;
    }
    return device->engine.disconnect(id, logical);
}

J2534_LONG PassThruDisconnect(J2534_ULONG id) {
    return disconnectChannel(id, false);
}

J2534_LONG PassThruLogicalDisconnect(J2534_ULONG id) {
    return disconnectChannel(id, true);
}

static J2534_LONG encodeMessage(const PASSTHRU_MSG &input, J2534_ULONG protocol, Message &output) {
    if (input.ProtocolID != protocol) {
        return ERR_MSG_PROTOCOL_ID;
    }
    if (!input.DataBuffer) {
        return ERR_NULL_PARAMETER;
    }
    if (!input.DataLength || input.DataLength > input.DataBufferSize ||
        input.DataLength > MAX_MESSAGE_BYTES) {
        return ERR_INVALID_MSG;
    }
    output.protocol = input.ProtocolID;
    output.handle = input.MsgHandle;
    output.txFlags = input.TxFlags;
    output.data.assign(input.DataBuffer, input.DataBuffer + input.DataLength);
    return STATUS_NOERROR;
}

// False when the buffer was too small and the data was cut.
static bool copyMessage(const Message &input, PASSTHRU_MSG &output) {
    J2534_ULONG count = std::min(static_cast<J2534_ULONG>(input.data.size()), output.DataBufferSize);
    output.ProtocolID = input.protocol;
    output.MsgHandle = input.handle;
    output.RxStatus = input.rxStatus;
    output.TxFlags = input.txFlags;
    output.Timestamp = input.timestamp;
    output.DataLength = count;
    output.ExtraDataIndex = std::min(input.extraIndex, count);
    if (count) {
        memcpy(output.DataBuffer, &input.data[0], count);
    }
    return count == input.data.size();
}

J2534_LONG PassThruQueueMsgs(J2534_ULONG id, PASSTHRU_MSG *messages, J2534_ULONG *count) {
    if (!count) {
        return ERR_NULL_PARAMETER;
    }
    J2534_ULONG requested = *count;
    *count = 0;
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    if (status) {
        return status;
    }
    if (!messages) {
        return ERR_NULL_PARAMETER;
    }
    if (requested > 0xffffffffUL / sizeof(PASSTHRU_MSG)) {
        return ERR_EXCEEDED_LIMIT;
    }
    for (J2534_ULONG i = 0; i < requested; ++i) {
        Message message;
        status = encodeMessage(messages[i], protocol, message);
        if (!status) {
            std::string reason;
            status = device->engine.queue(id, message, reason);
            if (status && !reason.empty()) {
                remember(reason);
            }
        }
        if (status) {
            return status;
        }
        *count += 1;
    }
    return STATUS_NOERROR;
}

J2534_LONG PassThruReadMsgs(J2534_ULONG id,
                            PASSTHRU_MSG *messages,
                            J2534_ULONG *count,
                            J2534_ULONG timeout) {
    if (!count) {
        return ERR_NULL_PARAMETER;
    }
    J2534_ULONG requested = *count;
    *count = 0;
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    if (status) {
        return status;
    }
    if (!messages) {
        return ERR_NULL_PARAMETER;
    }
    if (timeout > 30000) {
        return ERR_IOCTL_VALUE_NOT_SUPPORTED;
    }
    if (requested > 0xffffffffUL / sizeof(PASSTHRU_MSG)) {
        return ERR_EXCEEDED_LIMIT;
    }
    for (J2534_ULONG i = 0; i < requested; ++i) {
        if (!messages[i].DataBuffer) {
            return ERR_NULL_PARAMETER;
        }
    }
    if (!requested) {
        return STATUS_NOERROR;
    }
    std::vector<Message> taken;
    status = device->engine.read(id, taken, requested, timeout);
    if (status == ERR_DEVICE_NOT_CONNECTED) {
        remember(device->engine.faultMessage());
    }
    if (status == ERR_INVALID_CHANNEL_ID || status == ERR_DEVICE_NOT_CONNECTED) {
        return status;
    }
    // A message that does not fit is copied cut short and counted, so the caller can find it. The
    // messages after it go back to the head of the queue rather than being lost.
    for (size_t i = 0; i < taken.size(); ++i) {
        if (!copyMessage(taken[i], messages[i])) {
            device->engine.restore(id, taken, i + 1);
            *count = static_cast<J2534_ULONG>(i + 1);
            return ERR_BUFFER_TOO_SMALL;
        }
    }
    *count = static_cast<J2534_ULONG>(taken.size());
    return status;
}

J2534_LONG PassThruSelect(SCHANNELSET *set, J2534_ULONG type, J2534_ULONG timeout) {
    J2534_LONG status = checkDevice();
    if (status) {
        return status;
    }
    if (!set || !set->ChannelList) {
        return ERR_NULL_PARAMETER;
    }
    if (type != READABLE_TYPE) {
        return ERR_SELECT_TYPE_NOT_SUPPORTED;
    }
    if (timeout > 30000) {
        return ERR_IOCTL_VALUE_NOT_SUPPORTED;
    }
    if (set->ChannelCount > 5 || set->ChannelThreshold > set->ChannelCount) {
        return ERR_EXCEEDED_LIMIT;
    }
    std::vector<J2534_ULONG> ids;
    for (unsigned i = 0; i < set->ChannelCount; ++i) {
        J2534_ULONG protocol;
        status = checkChannel(set->ChannelList[i], protocol);
        if (status) {
            return status;
        }
        if (std::find(ids.begin(), ids.end(), set->ChannelList[i]) != ids.end()) {
            return ERR_INVALID_CHANNEL_ID;
        }
        ids.push_back(set->ChannelList[i]);
    }
    status = device->engine.select(ids, set->ChannelThreshold, timeout);
    if (status && status != ERR_BUFFER_EMPTY && status != ERR_TIMEOUT) {
        return status;
    }
    std::copy(ids.begin(), ids.end(), set->ChannelList);
    set->ChannelCount = static_cast<J2534_ULONG>(ids.size());
    return status;
}

J2534_LONG PassThruStartPeriodicMsg(J2534_ULONG id,
                                    PASSTHRU_MSG *message,
                                    J2534_ULONG *messageId,
                                    J2534_ULONG interval) {
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    if (status) {
        return status;
    }
    if (!message || !messageId) {
        return ERR_NULL_PARAMETER;
    }
    Message encoded;
    status = encodeMessage(*message, protocol, encoded);
    if (status) {
        return status;
    }
    std::string reason;
    status = device->engine.startPeriodic(id, encoded, interval, *messageId, reason);
    if (status && !reason.empty()) {
        remember(reason);
    }
    return status;
}

J2534_LONG PassThruStopPeriodicMsg(J2534_ULONG id, J2534_ULONG messageId) {
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    return status ? status : device->engine.stopPeriodic(id, messageId);
}

J2534_LONG PassThruStopMsgFilter(J2534_ULONG id, J2534_ULONG filterId) {
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    return status ? status : device->engine.stopFilter(id, filterId);
}

J2534_LONG PassThruStartMsgFilter(J2534_ULONG id,
                                  J2534_ULONG type,
                                  PASSTHRU_MSG *mask,
                                  PASSTHRU_MSG *pattern,
                                  J2534_ULONG *filterId) {
    J2534_ULONG protocol;
    J2534_LONG status = checkChannel(id, protocol);
    if (status) {
        return status;
    }
    if (!mask || !pattern || !filterId || !mask->DataBuffer || !pattern->DataBuffer) {
        return ERR_NULL_PARAMETER;
    }
    if (mask->ProtocolID != protocol || pattern->ProtocolID != protocol) {
        return ERR_MSG_PROTOCOL_ID;
    }
    if (mask->DataLength != pattern->DataLength || mask->TxFlags != pattern->TxFlags ||
        !mask->DataLength || mask->DataLength > 12 || mask->DataLength > mask->DataBufferSize ||
        pattern->DataLength > pattern->DataBufferSize) {
        return ERR_INVALID_MSG;
    }
    Message maskMessage;
    Message patternMessage;
    maskMessage.txFlags = mask->TxFlags;
    patternMessage.txFlags = pattern->TxFlags;
    maskMessage.data.assign(mask->DataBuffer, mask->DataBuffer + mask->DataLength);
    patternMessage.data.assign(pattern->DataBuffer, pattern->DataBuffer + pattern->DataLength);
    return device->engine.startFilter(id, type, maskMessage, patternMessage, *filterId);
}

J2534_LONG PassThruSetProgrammingVoltage(J2534_ULONG id, RESOURCE_STRUCT resources, J2534_ULONG) {
    J2534_LONG status = checkDevice(id);
    if (status) {
        return status;
    }
    if (!resources.ResourceListPtr) {
        return ERR_NULL_PARAMETER;
    }
    // The OP-COM protocol has no programming voltage command. Its relays and K-line pin routing
    // are not understood well enough to drive a pin.
    remember("the OP-COM adapter has no programming voltage output");
    return ERR_PIN_NOT_SUPPORTED;
}

J2534_LONG PassThruReadVersion(J2534_ULONG id, char *firmware, char *dll, char *api) {
    if (!firmware || !dll || !api) {
        return ERR_NULL_PARAMETER;
    }
    firmware[0] = 0;
    platform::copyText(dll, 80, "OpCom " OPCOM_VERSION_TAG);
    platform::copyText(api, 80, "05.00");
    J2534_LONG status = checkDevice(id);
    if (status) {
        return status;
    }
    platform::copyText(firmware, 80, ("OP-COM " + device->engine.firmware()).c_str());
    return STATUS_NOERROR;
}

J2534_LONG PassThruGetLastError(char *output) {
    if (!output) {
        return ERR_NULL_PARAMETER;
    }
    platform::copyText(output, 80, lastError);
    return STATUS_NOERROR;
}

static J2534_LONG configureChannelIoctl(J2534_ULONG channel, J2534_ULONG id, void *input, void *output) {
    if (output) {
        return ERR_NULL_REQUIRED;
    }
    if (!input) {
        return ERR_NULL_PARAMETER;
    }
    SCONFIG_LIST &list = *static_cast<SCONFIG_LIST *>(input);
    if (list.NumOfParams && !list.ConfigPtr) {
        return ERR_NULL_PARAMETER;
    }
    if (list.NumOfParams > 0xffffffffUL / sizeof(SCONFIG)) {
        return ERR_EXCEEDED_LIMIT;
    }
    // Stops at the first parameter the engine refuses.
    for (J2534_ULONG i = 0; i < list.NumOfParams; ++i) {
        J2534_LONG status;
        if (id == GET_CONFIG) {
            J2534_ULONG value = 0;
            status = device->engine.getConfig(channel, list.ConfigPtr[i].Parameter, value);
            if (!status) {
                list.ConfigPtr[i].Value = value;
            }
        } else {
            status = device->engine.setConfig(channel, list.ConfigPtr[i].Parameter, list.ConfigPtr[i].Value);
        }
        if (status) {
            return status;
        }
    }
    return STATUS_NOERROR;
}

static J2534_LONG clearChannelIoctl(J2534_ULONG channel, J2534_ULONG id, void *input, void *output) {
    if (id < CLEAR_TX_QUEUE || id > BUS_ON) {
        return ERR_IOCTL_ID_NOT_SUPPORTED;
    }
    if (input || output) {
        return ERR_NULL_REQUIRED;
    }
    return device->engine.clear(channel, id);
}

static bool protocolSupported(J2534_ULONG protocol) {
    return protocol == CAN || protocol == ISO15765_LOGICAL;
}

static J2534_LONG discoveryIoctl(J2534_ULONG target, J2534_ULONG operation, void *input, void *output) {
    J2534_LONG status = checkDevice(target);
    if (status) {
        return status;
    }
    if (!output || (operation == GET_PROTOCOL_INFO && !input)) {
        return ERR_NULL_PARAMETER;
    }
    if (operation == GET_DEVICE_INFO && input) {
        return ERR_NULL_REQUIRED;
    }
    SPARAM_LIST &list = *static_cast<SPARAM_LIST *>(output);
    if (list.NumOfParams && !list.ParamPtr) {
        return ERR_NULL_PARAMETER;
    }
    bool protocolKnown = false;
    if (operation == GET_PROTOCOL_INFO) {
        if (!protocolSupported(*static_cast<J2534_ULONG *>(input))) {
            return ERR_PROTOCOL_ID_NOT_SUPPORTED;
        }
        protocolKnown = true;
    }
    for (J2534_ULONG index = 0; index < list.NumOfParams; ++index) {
        SPARAM &parameter = list.ParamPtr[index];
        parameter.Supported = 0;
        if (operation == GET_DEVICE_INFO &&
            (parameter.Value == ENTIRE_DEVICE || parameter.Value == 1)) {
            if (parameter.Parameter == CAN_SUPPORTED || parameter.Parameter == ISO15765_PARAMETER) {
                parameter.Supported = 1;
                parameter.Value = 0x00010001; // One channel, also one simultaneous channel.
            }
        }
        if (protocolKnown &&
            (parameter.Parameter == MAX_REPEAT_MESSAGING || parameter.Parameter == MAX_REPEAT_MESSAGING_LENGTH)) {
            // MAX_REPEAT_MESSAGING is the 04.04 START_REPEAT_MESSAGE limit (0x8004, refused in PassThruIoctl),
            // so zero is the true figure. PassThruStartPeriodicMsg (SAE 7.3.12) is a separate feature, not reported here.
            parameter.Supported = 1;
            parameter.Value = 0;
        }
    }
    return STATUS_NOERROR;
}

J2534_LONG PassThruIoctl(J2534_ULONG target, J2534_ULONG id, void *input, void *output) {
    J2534_LONG status = checkDevice();
    if (status) {
        return status;
    }
    if (id == GET_DEVICE_INFO || id == GET_PROTOCOL_INFO) {
        return discoveryIoctl(target, id, input, output);
    }
    if (id == READ_PROG_VOLTAGE) {
        status = checkDevice(target);
        if (status) {
            return status;
        }
        if (!output) {
            return ERR_NULL_PARAMETER;
        }
        // SAE 7.4.4: with no programming voltage set, the commanded voltage is zero. The adapter has no
        // programming voltage (PassThruSetProgrammingVoltage is refused), so zero is always the answer.
        *static_cast<J2534_ULONG *>(output) = 0;
        return STATUS_NOERROR;
    }
    if (id == READ_PIN_VOLTAGE) {
        status = checkDevice(target);
        if (status) {
            return status;
        }
        remember("the OP-COM adapter cannot measure voltages");
        return ERR_NOT_SUPPORTED;
    }
    J2534_ULONG protocol;
    status = checkChannel(target, protocol);
    if (status) {
        return status;
    }
    switch (id) {
    case START_REPEAT_MESSAGE:
    case QUERY_REPEAT_MESSAGE:
    case STOP_REPEAT_MESSAGE:
        return ERR_NOT_SUPPORTED;
    case GET_CONFIG:
    case SET_CONFIG:
        return configureChannelIoctl(target, id, input, output);
    case FIVE_BAUD_INIT:
    case FAST_INIT:
        // SAE 7.4.5: these apply only to ISO 9141 and ISO 14230 channels.
        if (protocol != ISO9141 && protocol != ISO14230) {
            return ERR_IOCTL_ID_NOT_SUPPORTED;
        }
        // The adapter's K-line path is not understood; see docs/opcom-protocol.md.
        return ERR_NOT_SUPPORTED;
    case ADD_TO_FUNCT_MSG_LOOKUP_TABLE:
    case DELETE_FROM_FUNCT_MSG_LOOKUP_TABLE:
    case CLEAR_FUNCT_MSG_LOOKUP_TABLE:
        return ERR_IOCTL_ID_NOT_SUPPORTED;
    default:
        return clearChannelIoctl(target, id, input, output);
    }
}

} // namespace host
