// SPDX-License-Identifier: GPL-3.0-only
#include "platform.h"
#include <climits>
#include <cstdio>
#include <shlobj.h>
#include <stdexcept>
#include <windows.h>
#include <winsock2.h>

namespace platform {
uint32_t milliseconds() {
    return GetTickCount();
}

uint32_t microseconds() {
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) {
        QueryPerformanceFrequency(&frequency);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<uint32_t>((now.QuadPart * 1000000ULL) / static_cast<unsigned long long>(frequency.QuadPart));
}

void sleepMs(uint32_t duration) {
    Sleep(duration);
}

uint32_t processId() {
    return GetCurrentProcessId();
}

uint32_t threadId() {
    return GetCurrentThreadId();
}

ErrorPreserver::ErrorPreserver()
    : saved_(GetLastError()) {
}

ErrorPreserver::~ErrorPreserver() {
    SetLastError(saved_);
}

void utcTimestamp(char *text, size_t capacity) {
    SYSTEMTIME time;
    GetSystemTime(&time);
    format(text,
           capacity,
           "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
           time.wYear,
           time.wMonth,
           time.wDay,
           time.wHour,
           time.wMinute,
           time.wSecond,
           time.wMilliseconds);
}

std::string moduleDirectory(const void *anchor) {
    HMODULE module = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<const char *>(anchor),
                            &module)) {
        throw std::runtime_error("Cannot locate the driver module");
    }
    char path[MAX_PATH];
    DWORD length = GetModuleFileNameA(module, path, sizeof(path));
    if (!length || length >= sizeof(path)) {
        throw std::runtime_error("Module path too long");
    }
    char *separator = strrchr(path, '\\');
    if (!separator) {
        throw std::runtime_error("Invalid module path");
    }
    separator[1] = 0;
    return path;
}

bool fileExists(const std::string &path) {
    DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::string absolutePath(const std::string &path) {
    char full[MAX_PATH];
    DWORD length = GetFullPathNameA(path.c_str(), sizeof(full), full, NULL);
    if (!length || length >= sizeof(full)) {
        throw std::runtime_error("Cannot resolve the configuration path");
    }
    return full;
}

bool createDirectories(const std::string &path) {
    if (path.empty()) {
        return false;
    }
    // SHCreateDirectoryEx also creates missing parents and is available on XP.
    std::string directory = path;
    while (directory.size() > 3 && directory.back() == '\\') {
        directory.pop_back();
    }
    int result = SHCreateDirectoryExA(NULL, directory.c_str(), NULL);
    DWORD attributes = GetFileAttributesA(path.c_str());
    return (result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS ||
            result == ERROR_FILE_EXISTS) &&
           attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string appData(int folder) {
    char path[MAX_PATH];
    if (SHGetFolderPathA(NULL, folder, NULL, SHGFP_TYPE_CURRENT, path) != S_OK || !*path) {
        return "";
    }
    return std::string(path) + "\\OpCom\\";
}

std::string systemConfigPath() {
    std::string directory = appData(CSIDL_COMMON_APPDATA);
    return directory.empty() ? "" : directory + "opcom.ini";
}

std::string userLogDirectory() {
    std::string directory = appData(CSIDL_LOCAL_APPDATA);
    return directory.empty() ? "" : directory + "logs\\";
}

std::string readSetting(const std::string &path,
                        const char *section,
                        const char *key,
                        const char *fallback) {
    char text[256];
    DWORD length =
        GetPrivateProfileStringA(section, key, fallback, text, sizeof(text), path.c_str());
    if (length >= sizeof(text) - 1) {
        throw std::runtime_error("Configuration value too long");
    }
    return text;
}

unsigned readNumber(const std::string &path,
                    const char *section,
                    const char *key,
                    unsigned fallback) {
    return GetPrivateProfileIntA(section, key, fallback, path.c_str());
}

Library openLibrary(const std::string &path) {
    return LoadLibraryExA(path.c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

void *findSymbol(Library library, const char *name) {
    return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(library), name));
}

void closeLibrary(Library library) {
    FreeLibrary(static_cast<HMODULE>(library));
}

const char *nativeLibraryName() {
    return OPCOM_NATIVE_DLL;
}

bool readValue(const J2534_ULONG *source, J2534_ULONG &value) {
    SIZE_T count = 0;
    return source &&
           ReadProcessMemory(GetCurrentProcess(), source, &value, sizeof(value), &count) &&
           count == sizeof(value);
}

void appendLog(const char *path, const char *line, uint32_t maximumBytes) {
    HANDLE file = CreateFileA(path,
                              FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL,
                              OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL,
                              NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        return;
    }
    if (size.QuadPart >= maximumBytes) {
        CloseHandle(file);
        char previous[MAX_PATH];
        if (format(previous, sizeof(previous), "%s.1", path) < 0 ||
            !MoveFileExA(path, previous, MOVEFILE_REPLACE_EXISTING)) {
            return;
        }
        file = CreateFileA(path,
                           FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_DELETE,
                           NULL,
                           OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL,
                           NULL);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
    }
    DWORD count;
    WriteFile(file, line, static_cast<DWORD>(strlen(line)), &count, NULL);
    CloseHandle(file);
}

Mutex::Mutex()
    : handle_(new CRITICAL_SECTION) {
    InitializeCriticalSection(static_cast<CRITICAL_SECTION *>(handle_));
}

Mutex::~Mutex() {
    DeleteCriticalSection(static_cast<CRITICAL_SECTION *>(handle_));
    delete static_cast<CRITICAL_SECTION *>(handle_);
}

void Mutex::lock() {
    EnterCriticalSection(static_cast<CRITICAL_SECTION *>(handle_));
}

void Mutex::unlock() {
    LeaveCriticalSection(static_cast<CRITICAL_SECTION *>(handle_));
}

Semaphore::Semaphore()
    : handle_(CreateSemaphoreW(NULL, 0, LONG_MAX, NULL)) {
    if (!handle_) {
        throw std::runtime_error("CreateSemaphore failed");
    }
}

Semaphore::~Semaphore() {
    CloseHandle(static_cast<HANDLE>(handle_));
}

void Semaphore::post() {
    ReleaseSemaphore(static_cast<HANDLE>(handle_), 1, NULL);
}

void Semaphore::wait() {
    WaitForSingleObject(static_cast<HANDLE>(handle_), INFINITE);
}

bool Semaphore::waitFor(uint32_t timeoutMs) {
    return WaitForSingleObject(static_cast<HANDLE>(handle_), timeoutMs) == WAIT_OBJECT_0;
}

namespace {
struct ThreadStart {
    Thread::Entry entry;
    void *argument;
};

DWORD WINAPI runThread(LPVOID raw) {
    ThreadStart start = *static_cast<ThreadStart *>(raw);
    delete static_cast<ThreadStart *>(raw);
    start.entry(start.argument);
    return 0;
}
} // namespace

Thread::Thread()
    : handle_(NULL) {
}

Thread::~Thread() {
    join();
}

void Thread::start(Entry entry, void *argument) {
    join();
    ThreadStart *start = new ThreadStart{entry, argument};
    HANDLE thread = CreateThread(NULL, 0, runThread, start, 0, NULL);
    if (!thread) {
        delete start;
        throw std::runtime_error("Cannot start a worker thread");
    }
    handle_ = thread;
}

void Thread::join() {
    if (handle_) {
        WaitForSingleObject(static_cast<HANDLE>(handle_), INFINITE);
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = NULL;
    }
}

Lease::Lease()
    : handle_(-1) {
}

Lease::~Lease() {
    if (handle_ != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(handle_));
    }
}

bool Lease::acquire(const std::string &endpoint) {
    uint32_t hash = 2166136261U;
    for (unsigned char byte : endpoint) {
        hash ^= static_cast<unsigned char>(toupper(byte));
        hash *= 16777619U;
    }
    char name[80];
    format(name, sizeof(name), "Local\\OpCom-J2534-05-%08X", static_cast<unsigned>(hash));
    HANDLE event = CreateEventA(NULL, TRUE, FALSE, name);
    if (!event) {
        throw std::runtime_error("Device ownership event failed");
    }
    bool acquired = GetLastError() != ERROR_ALREADY_EXISTS;
    if (!acquired) {
        CloseHandle(event);
        return false;
    }
    handle_ = reinterpret_cast<intptr_t>(event);
    return true;
}

static HANDLE asHandle(intptr_t value) {
    return reinterpret_cast<HANDLE>(value);
}

// FTDI D2XX is loaded at run time. The driver then adds no import (the XP and Windows 7 import lists
// stay as they are) and still loads on a PC that has no FTDI driver.
namespace {
typedef ULONG FtStatus;
typedef void *FtHandle;

struct D2xxApi {
    FtStatus(WINAPI *createList)(DWORD *count);
    FtStatus(WINAPI *infoDetail)(DWORD index, DWORD *flags, DWORD *type, DWORD *id, DWORD *location,
                                 char *serial, char *description, FtHandle *handle);
    FtStatus(WINAPI *open)(int index, FtHandle *handle);
    FtStatus(WINAPI *close)(FtHandle handle);
    FtStatus(WINAPI *read)(FtHandle handle, void *data, DWORD size, DWORD *done);
    FtStatus(WINAPI *write)(FtHandle handle, void *data, DWORD size, DWORD *done);
    FtStatus(WINAPI *setBaud)(FtHandle handle, ULONG baud);
    FtStatus(WINAPI *setData)(FtHandle handle, UCHAR bits, UCHAR stop, UCHAR parity);
    FtStatus(WINAPI *setFlow)(FtHandle handle, USHORT flow, UCHAR on, UCHAR off);
    FtStatus(WINAPI *setTimeouts)(FtHandle handle, ULONG read, ULONG write);
    FtStatus(WINAPI *setLatency)(FtHandle handle, UCHAR milliseconds);
    FtStatus(WINAPI *purge)(FtHandle handle, ULONG mask);
    FtStatus(WINAPI *queueStatus)(FtHandle handle, DWORD *waiting);
    FtStatus(WINAPI *setDtr)(FtHandle handle);
    FtStatus(WINAPI *setRts)(FtHandle handle);
};

const DWORD OPCOM_FTDI_ID = 0x04034F50; // USB 0403:4F50, the OP-COM USB V2 cable

// Loaded once and kept for the life of the process.
const D2xxApi &d2xx() {
    static D2xxApi api;
    static bool loaded = false;
    if (loaded) {
        return api;
    }
    char directory[MAX_PATH];
    UINT length = GetSystemDirectoryA(directory, sizeof(directory));
    if (!length || length >= sizeof(directory) - 16) {
        throw std::runtime_error("cannot find the system folder to load ftd2xx.dll");
    }
    Library library = openLibrary(std::string(directory) + "\\ftd2xx.dll");
    if (!library) {
        throw std::runtime_error("ftd2xx.dll is not installed; install the FTDI or OP-COM cable driver");
    }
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
            throw std::runtime_error("ftd2xx.dll lacks a function the driver needs");
        }
    }
    loaded = true;
    return api;
}

// Waits until the cable has bytes for the host or the time is up. FT_Read waits for the full count,
// so it is only called once the queue says something is there. Returns the bytes waiting.
DWORD d2xxWaitReceive(const D2xxApi &api, FtHandle handle, uint32_t timeoutMs) {
    uint32_t deadline = GetTickCount() + timeoutMs;
    for (;;) {
        DWORD waiting = 0;
        if (api.queueStatus(handle, &waiting)) {
            throw std::runtime_error("D2XX device disconnected");
        }
        if (waiting || static_cast<int32_t>(deadline - GetTickCount()) <= 0) {
            return waiting;
        }
        Sleep(1);
    }
}
} // namespace

void Stream::openD2xx(const std::string &serial, unsigned baud, unsigned latencyMs) {
    close();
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
    d2xx_ = handle;
    // The same line settings as openCom: 8N1, no flow control, DTR and RTS asserted.
    if (api.setBaud(handle, baud) || api.setData(handle, 8, 0, 0) || api.setFlow(handle, 0, 0, 0) ||
        api.setLatency(handle, static_cast<UCHAR>(latencyMs)) || api.setDtr(handle) || api.setRts(handle) ||
        api.purge(handle, 3)) {
        throw std::runtime_error("D2XX port configuration failed");
    }
}

void Stream::close() {
    if (d2xx_) {
        d2xx().close(d2xx_);
        d2xx_ = NULL;
    }

    if (socket_ != -1) {
        closesocket(socket_);
        socket_ = -1;
    }

    if (serial_ != -1) {
        CloseHandle(asHandle(serial_));
        serial_ = -1;
    }

    if (winsock_) {
        WSACleanup();
        winsock_ = false;
    }
}

void Stream::openTcp(const std::string &host, unsigned port, uint32_t timeout) {
    close();
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) {
        throw std::runtime_error("WSAStartup failed");
    }

    winsock_ = true;
    socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == -1) {
        throw std::runtime_error("socket creation failed");
    }

    u_long nonblocking = 1;
    if (ioctlsocket(socket_, FIONBIO, &nonblocking)) {
        throw std::runtime_error("nonblocking socket failed");
    }

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons((u_short)port);
    address.sin_addr.s_addr = inet_addr(host.c_str());
    if (address.sin_addr.s_addr == INADDR_NONE) {
        throw std::runtime_error("Host must be an IPv4 address");
    }

    if (connect(socket_, (sockaddr *)&address, sizeof(address)) == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) {
            throw std::runtime_error("TCP connect failed");
        }
        fd_set writable;
        fd_set errors;
        FD_ZERO(&writable);
        FD_SET(socket_, &writable);
        FD_ZERO(&errors);
        FD_SET(socket_, &errors);
        timeval wait = {(long)(timeout / 1000), (long)(timeout % 1000) * 1000};
        if (select(0, NULL, &writable, &errors, &wait) <= 0 || FD_ISSET(socket_, &errors)) {
            throw std::runtime_error("TCP connect timed out or refused");
        }
        int error = 0;
        int errorLength = sizeof(error);
        if (getsockopt(socket_, SOL_SOCKET, SO_ERROR, (char *)&error, &errorLength) || error) {
            throw std::runtime_error("TCP connection failed");
        }
    }

    BOOL yes = TRUE;
    setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof(yes));
}

void Stream::openCom(const std::string &name, unsigned baud) {
    close();
    std::string path = name.compare(0, 4, "\\\\.\\") == 0 ? name : "\\\\.\\" + name;
    serial_ = reinterpret_cast<intptr_t>(CreateFileA(path.c_str(),
                                                     GENERIC_READ | GENERIC_WRITE,
                                                     0,
                                                     NULL,
                                                     OPEN_EXISTING,
                                                     FILE_FLAG_OVERLAPPED,
                                                     NULL));
    if (serial_ == -1) {
        throw std::runtime_error(std::string("cannot open configured COM port ") + name);
    }

    DCB dcb = {};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(asHandle(serial_), &dcb)) {
        throw std::runtime_error("GetCommState failed");
    }

    dcb.BaudRate = baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fAbortOnError = FALSE;
    COMMTIMEOUTS timeouts = {};
    if (!SetCommState(asHandle(serial_), &dcb) || !SetCommTimeouts(asHandle(serial_), &timeouts) ||
        !PurgeComm(asHandle(serial_), PURGE_RXCLEAR | PURGE_TXCLEAR)) {
        throw std::runtime_error("COM port configuration failed");
    }
}

bool Stream::alive() {
    if (socket_ != -1) {
        char byte;
        int rc = recv(socket_, &byte, 1, MSG_PEEK);
        return rc > 0 || (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    }

    if (serial_ != -1) {
        DWORD errors;
        COMSTAT status;
        return ClearCommError(asHandle(serial_), &errors, &status) != 0;
    }

    if (d2xx_) {
        DWORD waiting;
        return d2xx().queueStatus(d2xx_, &waiting) == 0;
    }

    return false;
}

size_t Stream::readSome(unsigned char *data, size_t max, uint32_t timeoutMs) {
    if (socket_ != -1) {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(socket_, &ready);
        timeval wait = {(long)(timeoutMs / 1000), (long)(timeoutMs % 1000) * 1000};
        int result = select(0, &ready, NULL, NULL, &wait);
        if (result == 0) {
            return 0;
        }
        if (result < 0) {
            throw std::runtime_error("TCP disconnected");
        }
        return transferTcp(data, max, 100, false);
    }
    if (d2xx_) {
        const D2xxApi &api = d2xx();
        DWORD waiting = d2xxWaitReceive(api, d2xx_, timeoutMs);
        if (!waiting) {
            return 0;
        }
        DWORD done = 0;
        if (api.read(d2xx_, data, waiting < max ? waiting : static_cast<DWORD>(max), &done)) {
            throw std::runtime_error("D2XX device disconnected");
        }
        return done;
    }
    if (serial_ == -1) {
        throw std::runtime_error("transport is closed");
    }
    // MAXDWORD interval and multiplier with a constant make ReadFile return at once when a byte is
    // waiting, and otherwise wait up to the constant for the first byte, so a part read is kept.
    COMMTIMEOUTS timeouts = {MAXDWORD, MAXDWORD, timeoutMs ? timeoutMs : 1, 0, 0};
    if (!SetCommTimeouts(asHandle(serial_), &timeouts)) {
        throw std::runtime_error("COM timeout configuration failed");
    }
    OVERLAPPED operation = {};
    operation.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!operation.hEvent) {
        throw std::runtime_error("COM event allocation failed");
    }
    DWORD transferred = 0;
    BOOL completed = ReadFile(asHandle(serial_), data, (DWORD)max, &transferred, &operation);
    if (!completed && GetLastError() == ERROR_IO_PENDING) {
        WaitForSingleObject(operation.hEvent, INFINITE);
        completed = GetOverlappedResult(asHandle(serial_), &operation, &transferred, FALSE);
    }
    CloseHandle(operation.hEvent);
    if (!completed) {
        throw std::runtime_error("Serial device disconnected");
    }
    return transferred;
}

uint32_t Stream::transferTcp(unsigned char *data, size_t size, uint32_t timeout, bool writing) {
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(socket_, &ready);
    timeval wait = {(long)(timeout / 1000), (long)(timeout % 1000) * 1000};

    int result;
    if (writing) {
        result = select(0, NULL, &ready, NULL, &wait);
    } else {
        result = select(0, &ready, NULL, NULL, &wait);
    }

    if (result <= 0) {
        throw std::runtime_error("TCP I/O deadline or connection error");
    }

    if (writing) {
        result = send(socket_, (const char *)data, (int)size, 0);
    } else {
        result = recv(socket_, (char *)data, (int)size, 0);
    }

    if (result == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
        return 0;
    }

    if (result <= 0) {
        throw std::runtime_error("TCP disconnected");
    }

    return (DWORD)result;
}

uint32_t Stream::transferCom(unsigned char *data, size_t size, uint32_t timeout, bool writing) {
    OVERLAPPED operation = {};
    operation.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!operation.hEvent) {
        throw std::runtime_error("COM event allocation failed");
    }

    DWORD transferred = 0;
    BOOL completed;
    if (writing) {
        completed = WriteFile(asHandle(serial_), data, (DWORD)size, &transferred, &operation);
    } else {
        completed = ReadFile(asHandle(serial_), data, (DWORD)size, &transferred, &operation);
    }

    if (!completed && GetLastError() == ERROR_IO_PENDING) {
        DWORD waitResult = WaitForSingleObject(operation.hEvent, timeout);
        if (waitResult == WAIT_OBJECT_0) {
            completed = GetOverlappedResult(asHandle(serial_), &operation, &transferred, FALSE);
        } else {
            // Cancellation must finish before the stack-owned OVERLAPPED and its event go away.
            CancelIo(asHandle(serial_));
            GetOverlappedResult(asHandle(serial_), &operation, &transferred, TRUE);
            completed = FALSE;
        }
    }

    CloseHandle(operation.hEvent);
    if (!completed || transferred == 0) {
        throw std::runtime_error("COM I/O deadline or disconnect");
    }

    return transferred;
}

uint32_t Stream::transferD2xx(unsigned char *data, size_t size, uint32_t timeout, bool writing) {
    const D2xxApi &api = d2xx();
    DWORD done = 0;
    if (writing) {
        if (api.setTimeouts(d2xx_, timeout, timeout) ||
            api.write(d2xx_, data, static_cast<DWORD>(size), &done)) {
            throw std::runtime_error("D2XX device disconnected");
        }
    } else {
        DWORD waiting = d2xxWaitReceive(api, d2xx_, timeout);
        if (waiting && api.read(d2xx_, data, waiting < size ? waiting : static_cast<DWORD>(size), &done)) {
            throw std::runtime_error("D2XX device disconnected");
        }
    }
    if (!done) {
        throw std::runtime_error("D2XX I/O deadline or disconnect");
    }
    return done;
}

} // namespace platform
