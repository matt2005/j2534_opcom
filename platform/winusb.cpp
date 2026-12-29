// SPDX-License-Identifier: GPL-3.0-only
// The OP-COM cable over WinUSB, for Transport=winusb. WinUSB and SetupAPI are loaded at run time, as
// ftd2xx.dll is, so the driver adds no import. The cable must have WinUSB bound to it through an INF
// that declares WINUSB_INTERFACE_GUID (packaging/winusb/opcom-winusb.inf). Built only with WINUSB=1;
// otherwise the transport refuses to open.
#include "ftdi_usb.h"
#include "platform.h"
#include <ctype.h>
#include <stdexcept>
#include <string>
#include <vector>
#include <windows.h>
#include <setupapi.h>
#include <winusb.h>
#ifdef OPCOM_WINUSB_TRACE
#include <stdio.h>
#endif

namespace platform {

#ifdef OPCOM_WINUSB

namespace {
// The interface GUID the WinUSB INF must declare for this cable. Chosen for this driver; it is not
// Microsoft's or FTDI's.
const GUID WINUSB_INTERFACE_GUID = {0x5e2c3b0a, 0x7f41, 0x4c8e, {0x9d, 0x3a, 0x0b, 0x6f, 0x2a, 0x1e, 0x7c, 0x44}};
const char OPCOM_VID_PID[] = "vid_0403&pid_4f50"; // the OP-COM USB V2 cable
const uint32_t PIPE_TIMEOUT_FLOOR_MS = 1; // a zero timeout means "no timeout" to WinUSB
// The pipe timeout makes the device fail a transfer on time. This extra wait only covers a device that never
// answers, after which the pipe is aborted.
const DWORD COMPLETION_SLACK_MS = 1000;

#ifdef OPCOM_WINUSB_TRACE
// Diagnostic build only (-DOPCOM_WINUSB_TRACE="<file>"). Each bulk transfer, timeout and error is recorded in
// memory with a performance-counter timestamp, and the lines are written to the file when the device closes.
// Nothing is written during a transfer, so the file I/O does not change the timing. Not part of the release build.
const size_t TRACE_LINES = 40000;
const size_t TRACE_WIDTH = 256;
char traceText[TRACE_LINES][TRACE_WIDTH];
size_t traceCount = 0;

void traceBytes(const char *tag, UCHAR pipe, const unsigned char *data, long count, DWORD error) {
    if (traceCount >= TRACE_LINES) {
        return;
    }
    char *line = traceText[traceCount++];
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    int used = snprintf(line, TRACE_WIDTH, "%lld %s pipe=%02X n=%ld err=%lu:", static_cast<long long>(now.QuadPart), tag,
                        pipe, count, static_cast<unsigned long>(error));
    for (long i = 0; data && i < count && used < static_cast<int>(TRACE_WIDTH) - 4; ++i) {
        used += snprintf(line + used, TRACE_WIDTH - used, " %02X", data[i]);
    }
}

void traceFlush() {
    FILE *file = fopen(OPCOM_WINUSB_TRACE, "a");
    if (file) {
        for (size_t i = 0; i < traceCount; ++i) {
            fprintf(file, "%s\n", traceText[i]);
        }
        fclose(file);
    }
    traceCount = 0;
}
#define TRACE_BYTES(...) traceBytes(__VA_ARGS__)
#define TRACE_FLUSH() traceFlush()
#else
#define TRACE_BYTES(...) ((void)0)
#define TRACE_FLUSH() ((void)0)
#endif

// The functions are looked up by name. decltype takes their types from the headers without linking.
struct WinUsbApi {
    decltype(&WinUsb_Initialize) initialize;
    decltype(&WinUsb_Free) free;
    decltype(&WinUsb_QueryInterfaceSettings) queryInterfaceSettings;
    decltype(&WinUsb_QueryPipe) queryPipe;
    decltype(&WinUsb_SetPipePolicy) setPipePolicy;
    decltype(&WinUsb_ControlTransfer) controlTransfer;
    decltype(&WinUsb_ReadPipe) readPipe;
    decltype(&WinUsb_WritePipe) writePipe;
    decltype(&WinUsb_AbortPipe) abortPipe;
};

struct SetupApi {
    decltype(&SetupDiGetClassDevsA) getClassDevs;
    decltype(&SetupDiEnumDeviceInterfaces) enumInterfaces;
    decltype(&SetupDiGetDeviceInterfaceDetailA) getDetail;
    decltype(&SetupDiDestroyDeviceInfoList) destroy;
};

template <class Function>
bool lookUp(HMODULE module, const char *name, Function &slot) {
    // Through void* so GCC does not flag the FARPROC to function-type cast (-Wcast-function-type).
    slot = reinterpret_cast<Function>(reinterpret_cast<void *>(GetProcAddress(module, name)));
    return slot != NULL;
}

// Loaded once, kept for the life of the process.
const WinUsbApi &winUsb() {
    static WinUsbApi api = {};
    static bool loaded = false;
    if (loaded) {
        return api;
    }
    HMODULE module = LoadLibraryA("winusb.dll");
    if (!module || !lookUp(module, "WinUsb_Initialize", api.initialize) ||
        !lookUp(module, "WinUsb_Free", api.free) ||
        !lookUp(module, "WinUsb_QueryInterfaceSettings", api.queryInterfaceSettings) ||
        !lookUp(module, "WinUsb_QueryPipe", api.queryPipe) ||
        !lookUp(module, "WinUsb_SetPipePolicy", api.setPipePolicy) ||
        !lookUp(module, "WinUsb_ControlTransfer", api.controlTransfer) ||
        !lookUp(module, "WinUsb_ReadPipe", api.readPipe) ||
        !lookUp(module, "WinUsb_WritePipe", api.writePipe) ||
        !lookUp(module, "WinUsb_AbortPipe", api.abortPipe)) {
        throw std::runtime_error("winusb.dll is not available; WinUSB needs Windows 7 or later");
    }
    loaded = true;
    return api;
}

const SetupApi &setupApi() {
    static SetupApi api = {};
    static bool loaded = false;
    if (loaded) {
        return api;
    }
    HMODULE module = LoadLibraryA("setupapi.dll");
    if (!module || !lookUp(module, "SetupDiGetClassDevsA", api.getClassDevs) ||
        !lookUp(module, "SetupDiEnumDeviceInterfaces", api.enumInterfaces) ||
        !lookUp(module, "SetupDiGetDeviceInterfaceDetailA", api.getDetail) ||
        !lookUp(module, "SetupDiDestroyDeviceInfoList", api.destroy)) {
        throw std::runtime_error("setupapi.dll is not available");
    }
    loaded = true;
    return api;
}

// The USB device of one cable, through WinUSB. Its handles are closed with it. The file is opened
// overlapped because WinUSB refuses a synchronous handle here; each direction therefore waits on its own event.
class WinUsbDevice : public UsbDevice {
    const WinUsbApi &api_;
    HANDLE file_;
    WINUSB_INTERFACE_HANDLE winusb_;
    UCHAR in_;
    UCHAR out_;
    // One OVERLAPPED per direction. The session's reader thread polls the IN pipe while the caller writes the OUT
    // pipe; a shared OVERLAPPED let one transfer's completion be read as the other's (the write reported the
    // read's two-byte status packet), so the replies were lost.
    OVERLAPPED controlOverlapped_;
    OVERLAPPED readOverlapped_;
    OVERLAPPED writeOverlapped_;

    void setTimeout(UCHAR pipe, uint32_t timeoutMs) {
        ULONG value = timeoutMs ? timeoutMs : PIPE_TIMEOUT_FLOOR_MS;
        if (!api_.setPipePolicy(winusb_, pipe, PIPE_TRANSFER_TIMEOUT, sizeof(value), &value)) {
            throw std::runtime_error("WinUSB timeout setting failed");
        }
    }

    // Waits for the transfer that was started on overlapped. Returns the bytes moved, or -1 on a timeout.
    // Any other failure throws.
    long finish(OVERLAPPED &overlapped, UCHAR pipe, uint32_t timeoutMs) {
        if (WaitForSingleObject(overlapped.hEvent, timeoutMs + COMPLETION_SLACK_MS) != WAIT_OBJECT_0) {
            TRACE_BYTES("wait-expired", pipe, NULL, 0, 0);
            api_.abortPipe(winusb_, pipe);
            WaitForSingleObject(overlapped.hEvent, COMPLETION_SLACK_MS);
            TRACE_BYTES("abort-wait", pipe, NULL, 0, 0);
        }
        DWORD done = 0;
        if (!GetOverlappedResult(file_, &overlapped, &done, FALSE)) {
            DWORD error = GetLastError();
            TRACE_BYTES("result-error", pipe, NULL, 0, error);
            if (error == ERROR_SEM_TIMEOUT || error == ERROR_OPERATION_ABORTED) {
                return -1;
            }
            throw std::runtime_error("WinUSB transfer failed (Windows error " + std::to_string(error) +
                                     "); the cable may have been unplugged");
        }
        return static_cast<long>(done);
    }

  public:
    WinUsbDevice(const WinUsbApi &api, HANDLE file, WINUSB_INTERFACE_HANDLE winusb)
        : api_(api), file_(file), winusb_(winusb), in_(0), out_(0) {
        USB_INTERFACE_DESCRIPTOR interfaceDescriptor = {};
        if (!api_.queryInterfaceSettings(winusb_, 0, &interfaceDescriptor)) {
            throw std::runtime_error("WinUSB cannot read the cable's interface");
        }
        for (UCHAR i = 0; i < interfaceDescriptor.bNumEndpoints; ++i) {
            WINUSB_PIPE_INFORMATION pipe = {};
            if (!api_.queryPipe(winusb_, 0, i, &pipe) || pipe.PipeType != UsbdPipeTypeBulk) {
                continue;
            }
            if (pipe.PipeId & USB_ENDPOINT_DIRECTION_MASK) {
                in_ = pipe.PipeId;
            } else {
                out_ = pipe.PipeId;
            }
        }
        if (!in_ || !out_) {
            throw std::runtime_error("the cable has no bulk endpoints");
        }
        for (OVERLAPPED *overlapped : {&controlOverlapped_, &readOverlapped_, &writeOverlapped_}) {
            ZeroMemory(overlapped, sizeof(*overlapped));
            overlapped->hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
            if (!overlapped->hEvent) {
                throw std::runtime_error("cannot create an event for WinUSB transfers");
            }
        }
    }

    ~WinUsbDevice() {
        TRACE_FLUSH();
        CloseHandle(controlOverlapped_.hEvent);
        CloseHandle(readOverlapped_.hEvent);
        CloseHandle(writeOverlapped_.hEvent);
        api_.free(winusb_);
        CloseHandle(file_);
    }

    void vendorOut(uint8_t request, uint16_t value, uint16_t index, uint32_t timeoutMs) override {
        setTimeout(0, timeoutMs);
        WINUSB_SETUP_PACKET setup = {};
        setup.RequestType = 0x40; // vendor, device, host to device
        setup.Request = request;
        setup.Value = value;
        setup.Index = index;
        ResetEvent(controlOverlapped_.hEvent);
        ULONG done = 0;
        if (!api_.controlTransfer(winusb_, setup, NULL, 0, &done, &controlOverlapped_) &&
            GetLastError() != ERROR_IO_PENDING) {
            throw std::runtime_error("the cable rejected a setup request");
        }
        if (finish(controlOverlapped_, 0, timeoutMs) < 0) {
            throw std::runtime_error("the cable did not answer a setup request");
        }
    }

    size_t bulkIn(unsigned char *data, size_t size, uint32_t timeoutMs) override {
        setTimeout(in_, timeoutMs);
        ResetEvent(readOverlapped_.hEvent);
        ULONG done = 0;
        BOOL started = api_.readPipe(winusb_, in_, data, static_cast<ULONG>(size), &done, &readOverlapped_);
        DWORD startError = started ? 0 : GetLastError();
        TRACE_BYTES("in-start", in_, NULL, static_cast<long>(done), startError);
        if (!started && startError != ERROR_IO_PENDING) {
            throw std::runtime_error("WinUSB read failed; the cable may have been unplugged");
        }
        long moved = finish(readOverlapped_, in_, timeoutMs);
        TRACE_BYTES("in", in_, moved > static_cast<long>(size) ? NULL : data, moved < 0 ? 0 : moved, 0);
        return moved < 0 ? 0 : static_cast<size_t>(moved);
    }

    void bulkOut(const unsigned char *data, size_t size, uint32_t timeoutMs) override {
        setTimeout(out_, timeoutMs);
        ResetEvent(writeOverlapped_.hEvent);
        ULONG done = 0;
        BOOL started = api_.writePipe(winusb_, out_, const_cast<unsigned char *>(data), static_cast<ULONG>(size),
                                      &done, &writeOverlapped_);
        DWORD startError = started ? 0 : GetLastError();
        TRACE_BYTES("out-start", out_, NULL, static_cast<long>(done), startError);
        if (!started && startError != ERROR_IO_PENDING) {
            throw std::runtime_error("WinUSB write failed");
        }
        long moved = finish(writeOverlapped_, out_, timeoutMs);
        TRACE_BYTES("out", out_, moved > static_cast<long>(size) ? NULL : data, moved < 0 ? 0 : moved, 0);
        if (moved != static_cast<long>(size)) {
            throw std::runtime_error("WinUSB write failed or timed out");
        }
    }
};

bool containsIgnoringCase(const std::string &text, const std::string &word) {
    std::string lower = text;
    std::string needle = word;
    for (size_t i = 0; i < lower.size(); ++i) {
        lower[i] = static_cast<char>(tolower(static_cast<unsigned char>(lower[i])));
    }
    for (size_t i = 0; i < needle.size(); ++i) {
        needle[i] = static_cast<char>(tolower(static_cast<unsigned char>(needle[i])));
    }
    return lower.find(needle) != std::string::npos;
}

// The WinUSB device of the cable. An empty serial takes the first cable that is not already open.
WinUsbDevice *openDevice(const std::string &serial) {
    const WinUsbApi &usb = winUsb();
    const SetupApi &setup = setupApi();
    HDEVINFO devices = setup.getClassDevs(&WINUSB_INTERFACE_GUID, NULL, NULL,
                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("cannot list WinUSB devices");
    }
    bool busy = false;
    DWORD initializeError = 0;
    WinUsbDevice *device = NULL;
    for (DWORD index = 0; !device; ++index) {
        SP_DEVICE_INTERFACE_DATA interfaceData = {};
        interfaceData.cbSize = sizeof(interfaceData);
        if (!setup.enumInterfaces(devices, NULL, &WINUSB_INTERFACE_GUID, index, &interfaceData)) {
            break;
        }
        DWORD size = 0;
        setup.getDetail(devices, &interfaceData, NULL, 0, &size, NULL);
        std::vector<char> buffer(size);
        SP_DEVICE_INTERFACE_DETAIL_DATA_A *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A *>(&buffer[0]);
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!setup.getDetail(devices, &interfaceData, detail, size, NULL, NULL)) {
            continue;
        }
        std::string path = detail->DevicePath;
        if (!containsIgnoringCase(path, OPCOM_VID_PID) ||
            (!serial.empty() && !containsIgnoringCase(path, serial))) {
            continue;
        }
        HANDLE file = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            busy = true;
            continue;
        }
        WINUSB_INTERFACE_HANDLE winusb = NULL;
        if (!usb.initialize(file, &winusb)) {
            initializeError = GetLastError();
            CloseHandle(file);
            continue;
        }
        try {
            device = new WinUsbDevice(usb, file, winusb);
        } catch (...) {
            usb.free(winusb);
            CloseHandle(file);
            setup.destroy(devices);
            throw;
        }
    }
    setup.destroy(devices);
    if (!device) {
        if (busy) {
            throw std::runtime_error("the OP-COM cable is open in another program");
        }
        if (initializeError) {
            throw std::runtime_error("WinUSB could not open the OP-COM cable (Windows error " +
                                     std::to_string(initializeError) + ")");
        }
        throw std::runtime_error("no OP-COM cable found through WinUSB");
    }
    return device;
}
} // namespace

FtdiCable *winusbOpen(const std::string &serial, unsigned baud, unsigned latencyMs) {
    // FtdiCable takes the device and closes it when the setup fails.
    return new FtdiCable(openDevice(serial), baud, latencyMs);
}

#else

FtdiCable *winusbOpen(const std::string &, unsigned, unsigned) {
    throw std::runtime_error("The WinUSB transport is not built into this driver; rebuild with WINUSB=1");
}

#endif

} // namespace platform
