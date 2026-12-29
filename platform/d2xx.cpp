// SPDX-License-Identifier: GPL-3.0-only
// FTDI D2XX transport, shared by Windows and Linux. FTDI's library is loaded at run time by
// loadD2xxLibrary (platform/windows.cpp and platform/posix.cpp), so nothing links against it. The
// code is compiled only when the build sets D2XX=1 (OPCOM_D2XX); otherwise the transport refuses to open.
#include "platform.h"
#include <stdexcept>
#include <stdint.h>
#include <string>

namespace platform {

#if defined(OPCOM_D2XX)

#ifdef _WIN32
#define D2XX_CALL __stdcall
const char *const D2XX_LIBRARY = "ftd2xx.dll";
#else
#define D2XX_CALL
const char *const D2XX_LIBRARY = "libftd2xx.so";
#endif

namespace {
// The FTDI types as ftd2xx.h declares them on both platforms: 32-bit DWORD and ULONG, 16-bit USHORT,
// 8-bit UCHAR. Linux's WinTypes.h uses the same widths, so one table serves both.
typedef uint32_t DWORD;
typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef ULONG FtStatus;
typedef void *FtHandle;

struct D2xxApi {
    FtStatus(D2XX_CALL *createList)(DWORD *count);
    FtStatus(D2XX_CALL *infoDetail)(DWORD index, DWORD *flags, DWORD *type, DWORD *id, DWORD *location,
                                    char *serial, char *description, FtHandle *handle);
    FtStatus(D2XX_CALL *open)(int index, FtHandle *handle);
    FtStatus(D2XX_CALL *close)(FtHandle handle);
    FtStatus(D2XX_CALL *read)(FtHandle handle, void *data, DWORD size, DWORD *done);
    FtStatus(D2XX_CALL *write)(FtHandle handle, void *data, DWORD size, DWORD *done);
    FtStatus(D2XX_CALL *setBaud)(FtHandle handle, ULONG baud);
    FtStatus(D2XX_CALL *setData)(FtHandle handle, UCHAR bits, UCHAR stop, UCHAR parity);
    FtStatus(D2XX_CALL *setFlow)(FtHandle handle, USHORT flow, UCHAR on, UCHAR off);
    FtStatus(D2XX_CALL *setTimeouts)(FtHandle handle, ULONG read, ULONG write);
    FtStatus(D2XX_CALL *setLatency)(FtHandle handle, UCHAR milliseconds);
    FtStatus(D2XX_CALL *purge)(FtHandle handle, ULONG mask);
    FtStatus(D2XX_CALL *queueStatus)(FtHandle handle, DWORD *waiting);
    FtStatus(D2XX_CALL *setDtr)(FtHandle handle);
    FtStatus(D2XX_CALL *setRts)(FtHandle handle);
};

const DWORD OPCOM_FTDI_ID = 0x04034F50; // USB 0403:4F50, the OP-COM USB V2 cable

// Loaded once and kept for the life of the process.
const D2xxApi &d2xx() {
    static D2xxApi api;
    static bool loaded = false;
    if (loaded) {
        return api;
    }
    Library library = loadD2xxLibrary();
    struct Entry {
        const char *name;
        void **slot;
    };
    const Entry entries[] = {
        {"FT_CreateDeviceInfoList", reinterpret_cast<void **>(&api.createList)},
        {"FT_GetDeviceInfoDetail", reinterpret_cast<void **>(&api.infoDetail)},
        {"FT_Open", reinterpret_cast<void **>(&api.open)},
        {"FT_Close", reinterpret_cast<void **>(&api.close)},
        {"FT_Read", reinterpret_cast<void **>(&api.read)},
        {"FT_Write", reinterpret_cast<void **>(&api.write)},
        {"FT_SetBaudRate", reinterpret_cast<void **>(&api.setBaud)},
        {"FT_SetDataCharacteristics", reinterpret_cast<void **>(&api.setData)},
        {"FT_SetFlowControl", reinterpret_cast<void **>(&api.setFlow)},
        {"FT_SetTimeouts", reinterpret_cast<void **>(&api.setTimeouts)},
        {"FT_SetLatencyTimer", reinterpret_cast<void **>(&api.setLatency)},
        {"FT_Purge", reinterpret_cast<void **>(&api.purge)},
        {"FT_GetQueueStatus", reinterpret_cast<void **>(&api.queueStatus)},
        {"FT_SetDtr", reinterpret_cast<void **>(&api.setDtr)},
        {"FT_SetRts", reinterpret_cast<void **>(&api.setRts)},
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        *entries[i].slot = findSymbol(library, entries[i].name);
        if (!*entries[i].slot) {
            closeLibrary(library);
            throw std::runtime_error(std::string(D2XX_LIBRARY) + " lacks a function the driver needs");
        }
    }
    loaded = true;
    return api;
}

// Waits until the cable has bytes for the host or the time is up. FT_Read waits for the full count,
// so it is only called once the queue says something is there. Returns the bytes waiting.
DWORD d2xxWaitReceive(const D2xxApi &api, FtHandle handle, uint32_t timeoutMs) {
    uint32_t deadline = milliseconds() + timeoutMs;
    for (;;) {
        DWORD waiting = 0;
        if (api.queueStatus(handle, &waiting)) {
            throw std::runtime_error("D2XX device disconnected");
        }
        if (waiting || static_cast<int32_t>(deadline - milliseconds()) <= 0) {
            return waiting;
        }
        sleepMs(1);
    }
}
} // namespace

void *d2xxOpen(const std::string &serial, unsigned baud, unsigned latencyMs) {
    const D2xxApi &api = d2xx();
    DWORD count = 0;
    if (api.createList(&count)) {
        throw std::runtime_error("D2XX device enumeration failed");
    }
    int index = -1;
    bool busy = false;
    for (DWORD i = 0; i < count && index < 0; ++i) {
        DWORD flags = 0;
        DWORD type = 0;
        DWORD id = 0;
        DWORD location = 0;
        char number[64] = {};
        char description[64] = {};
        FtHandle unused = NULL;
        if (api.infoDetail(i, &flags, &type, &id, &location, number, description, &unused)) {
            continue;
        }
        bool wanted = serial.empty() ? id == OPCOM_FTDI_ID : serial == number;
        if (!wanted) {
            continue;
        }
        if (flags & 1) { // FT_FLAGS_OPENED: another program has it
            busy = true;
            continue;
        }
        index = static_cast<int>(i);
    }
    if (index < 0) {
        throw std::runtime_error(busy ? "the OP-COM cable is open in another program"
                                      : "no OP-COM cable found through D2XX");
    }
    FtHandle handle = NULL;
    if (api.open(index, &handle) || !handle) {
        throw std::runtime_error("cannot open the OP-COM cable through D2XX");
    }
    // The same line settings as openCom: 8N1, no flow control, DTR and RTS asserted.
    if (api.setBaud(handle, baud) || api.setData(handle, 8, 0, 0) || api.setFlow(handle, 0, 0, 0) ||
        api.setLatency(handle, static_cast<UCHAR>(latencyMs)) || api.setDtr(handle) || api.setRts(handle) ||
        api.purge(handle, 3)) {
        api.close(handle);
        throw std::runtime_error("D2XX port configuration failed");
    }
    return handle;
}

void d2xxClose(void *handle) {
    d2xx().close(handle);
}

bool d2xxAlive(void *handle) {
    DWORD waiting;
    return d2xx().queueStatus(handle, &waiting) == 0;
}

size_t d2xxReadSome(void *handle, unsigned char *data, size_t max, uint32_t timeoutMs) {
    const D2xxApi &api = d2xx();
    DWORD waiting = d2xxWaitReceive(api, handle, timeoutMs);
    if (!waiting) {
        return 0;
    }
    DWORD done = 0;
    if (api.read(handle, data, waiting < max ? waiting : static_cast<DWORD>(max), &done)) {
        throw std::runtime_error("D2XX device disconnected");
    }
    return done;
}

uint32_t d2xxTransfer(void *handle, unsigned char *data, size_t size, uint32_t timeout, bool writing) {
    const D2xxApi &api = d2xx();
    DWORD done = 0;
    if (writing) {
        if (api.setTimeouts(handle, timeout, timeout) ||
            api.write(handle, data, static_cast<DWORD>(size), &done)) {
            throw std::runtime_error("D2XX device disconnected");
        }
    } else {
        DWORD waiting = d2xxWaitReceive(api, handle, timeout);
        if (waiting && api.read(handle, data, waiting < size ? waiting : static_cast<DWORD>(size), &done)) {
            throw std::runtime_error("D2XX device disconnected");
        }
    }
    if (!done) {
        throw std::runtime_error("D2XX I/O deadline or disconnect");
    }
    return done;
}

#else

// Built without D2XX support (D2XX=1 turns it on).
void *d2xxOpen(const std::string &, unsigned, unsigned) {
    throw std::runtime_error("The d2xx transport is not built into this driver; rebuild with D2XX=1");
}

void d2xxClose(void *) {
}

bool d2xxAlive(void *) {
    return false;
}

size_t d2xxReadSome(void *, unsigned char *, size_t, uint32_t) {
    throw std::runtime_error("transport is closed");
}

uint32_t d2xxTransfer(void *, unsigned char *, size_t, uint32_t, bool) {
    throw std::runtime_error("transport is closed");
}

#endif

void Stream::openD2xx(const std::string &serial, unsigned baud, unsigned latencyMs) {
    close();
    d2xx_ = d2xxOpen(serial, baud, latencyMs);
}

} // namespace platform
