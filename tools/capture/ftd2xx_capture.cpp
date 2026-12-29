// SPDX-License-Identifier: GPL-3.0-only
// Logging shim for FTDI's D2XX library. Installed in place of ftd2xx.dll (and of opcomusb.dll, which
// the original OP-COM software ships as a renamed copy of it), it logs every call that carries
// configuration or data and passes all of them on to the real library, which sits beside it as
// <name>_real.dll. It is passive: it never sends, drops or changes a byte, so the software and the
// cable behave as they do without it. It writes `ftdi-capture.log` beside the DLL, one line per call:
//   +<ms since first call> t<thread> <dll> <call> <arguments> -> <result>
// Data lines carry the bytes as hex. EEPROM writes are logged with the prefix "EEPROM WRITE".
// Build: make capture (32-bit; the OP-COM software is a 32-bit program). See tools/capture/README.md.
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {

const char *LOG_NAME = "ftdi-capture.log";
const DWORD MAX_LOGGED_BYTES = 2048;
const size_t MAX_PENDING = 32;

HANDLE logFile = INVALID_HANDLE_VALUE;
CRITICAL_SECTION logLock;
LARGE_INTEGER startCount;
LARGE_INTEGER frequency;
char moduleTag[64] = "?";

struct Pending {
    const void *overlapped;
    unsigned char *buffer;
    DWORD size;
};
Pending pending[MAX_PENDING];

void emit(const char *line, size_t length) {
    if (logFile != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(logFile, line, static_cast<DWORD>(length), &written, NULL);
    }
}

// One line, written with a single WriteFile on an append handle so the copies of this DLL loaded
// under two names do not interleave inside a line.
void logLine(const char *pattern, ...) __attribute__((format(printf, 1, 2)));
void logLine(const char *pattern, ...) {
    EnterCriticalSection(&logLock);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    unsigned long milliseconds =
        static_cast<unsigned long>((now.QuadPart - startCount.QuadPart) * 1000 / frequency.QuadPart);
    char line[512 + MAX_LOGGED_BYTES * 3];
    int used = snprintf(line, sizeof(line), "+%lu t%lu %s ", milliseconds, GetCurrentThreadId(), moduleTag);
    va_list arguments;
    va_start(arguments, pattern);
    used += vsnprintf(line + used, sizeof(line) - used - 2, pattern, arguments);
    va_end(arguments);
    line[used++] = '\r';
    line[used++] = '\n';
    emit(line, static_cast<size_t>(used));
    LeaveCriticalSection(&logLock);
}

// "n bytes: 01 00 AA AB", cut at MAX_LOGGED_BYTES.
void logData(const char *call, const void *data, DWORD size, const char *tail) {
    char hex[MAX_LOGGED_BYTES * 3 + 1];
    DWORD shown = size < MAX_LOGGED_BYTES ? size : MAX_LOGGED_BYTES;
    const unsigned char *bytes = static_cast<const unsigned char *>(data);
    for (DWORD i = 0; i < shown; ++i) {
        snprintf(hex + i * 3, 4, "%02X ", bytes[i]);
    }
    hex[shown * 3] = 0;
    logLine("%s %lu bytes%s: %s%s",
            call,
            static_cast<unsigned long>(size),
            size > shown ? " (cut)" : "",
            hex,
            tail);
}

} // namespace

// Pointers to the real library's functions, filled in at load. The stubs below jump through them.
#define LOGGED_LIST(X) \
    X(FT_Open) X(FT_OpenEx) X(FT_Close) X(FT_Read) X(FT_Write) X(FT_ResetDevice) X(FT_ResetPort) \
    X(FT_CyclePort) X(FT_SetBaudRate) X(FT_SetDivisor) X(FT_SetDataCharacteristics) X(FT_SetFlowControl) \
    X(FT_SetDtr) X(FT_ClrDtr) X(FT_SetRts) X(FT_ClrRts) X(FT_SetChars) X(FT_Purge) X(FT_SetTimeouts) \
    X(FT_SetLatencyTimer) X(FT_SetBitMode) X(FT_SetUSBParameters) X(FT_SetBreakOn) X(FT_SetBreakOff) \
    X(FT_SetDeadmanTimeout) X(FT_ListDevices) X(FT_EraseEE) X(FT_WriteEE) X(FT_EE_Program) \
    X(FT_EE_ProgramEx) X(FT_EE_UAWrite) X(FT_W32_CreateFile) X(FT_W32_CloseHandle) X(FT_W32_ReadFile) \
    X(FT_W32_WriteFile) X(FT_W32_GetOverlappedResult) X(FT_W32_SetCommState) X(FT_W32_SetCommTimeouts) \
    X(FT_W32_PurgeComm) X(FT_W32_EscapeCommFunction)
#define PASS_LIST(X) \
    X(FT_IoCtl) X(FT_GetModemStatus) X(FT_GetQueueStatus) X(FT_SetEventNotification) \
    X(FT_GetEventStatus) X(FT_GetStatus) X(FT_SetWaitMask) X(FT_WaitOnMask) X(FT_GetLatencyTimer) \
    X(FT_GetBitMode) X(FT_ReadEE) X(FT_EE_Read) X(FT_EE_UARead) X(FT_EE_UASize) X(FT_EE_ReadEx) \
    X(FT_W32_ClearCommBreak) X(FT_W32_ClearCommError) X(FT_W32_GetCommModemStatus) \
    X(FT_W32_GetCommState) X(FT_W32_GetCommTimeouts) X(FT_W32_GetLastError) X(FT_W32_SetCommBreak) \
    X(FT_W32_SetCommMask) X(FT_W32_SetupComm) X(FT_W32_WaitCommEvent) X(FT_W32_CancelIo) \
    X(FT_W32_GetCommMask) X(FT_GetDeviceInfo) X(FT_StopInTask) X(FT_RestartInTask) \
    X(FT_SetResetPipeRetryCount) X(FT_CreateDeviceInfoList) X(FT_GetDeviceInfoList) \
    X(FT_GetDeviceInfoDetail) X(FT_GetDriverVersion) X(FT_GetLibraryVersion) X(FT_Rescan) \
    X(FT_Reload) X(FT_GetComPortNumber)
#define ALL_LIST(X) LOGGED_LIST(X) PASS_LIST(X)

#define POINTER(name) void *p_##name = NULL;
extern "C" {
ALL_LIST(POINTER)
}

// The functions the shim does not log: a bare jump, so the real function sees the caller's own
// stack and arguments unchanged.
#define STUB(name)                                                                \
    extern "C" __declspec(dllexport) __attribute__((naked)) void name(void) {      \
        __asm__("jmp *_p_" #name);                                                 \
    }
PASS_LIST(STUB)

namespace {

typedef ULONG Status;
typedef void *Handle;
#define REAL(name, type) (reinterpret_cast<type>(p_##name))
#define CALL __stdcall

Pending *findPending(const void *overlapped) {
    for (size_t i = 0; i < MAX_PENDING; ++i) {
        if (pending[i].overlapped == overlapped) {
            return &pending[i];
        }
    }
    return NULL;
}

DWORD w32LastError(Handle handle) {
    return REAL(FT_W32_GetLastError, DWORD(CALL *)(Handle))(handle);
}

} // namespace

#define EXPORT extern "C" __declspec(dllexport)

EXPORT Status CALL FT_Open(int index, Handle *handle) {
    Status status = REAL(FT_Open, Status(CALL *)(int, Handle *))(index, handle);
    logLine("FT_Open index=%d -> status=%lu handle=%p", index, status, handle ? *handle : NULL);
    return status;
}

EXPORT Status CALL FT_OpenEx(void *argument, DWORD flags, Handle *handle) {
    // FT_OPEN_BY_SERIAL_NUMBER=1, _BY_DESCRIPTION=2, _BY_LOCATION=4: the argument is a string for 1 and 2.
    char text[96] = "";
    if ((flags & 3) && argument) {
        snprintf(text, sizeof(text), " \"%s\"", static_cast<const char *>(argument));
    }
    Status status = REAL(FT_OpenEx, Status(CALL *)(void *, DWORD, Handle *))(argument, flags, handle);
    logLine("FT_OpenEx flags=0x%lX%s -> status=%lu handle=%p", flags, text, status, handle ? *handle : NULL);
    return status;
}

EXPORT Status CALL FT_Close(Handle handle) {
    Status status = REAL(FT_Close, Status(CALL *)(Handle))(handle);
    logLine("FT_Close %p -> status=%lu", handle, status);
    return status;
}

EXPORT Status CALL FT_Read(Handle handle, void *buffer, DWORD size, DWORD *received) {
    Status status = REAL(FT_Read, Status(CALL *)(Handle, void *, DWORD, DWORD *))(handle, buffer, size, received);
    // Reads that return nothing are polls; only data is worth a line.
    if (received && *received) {
        char tail[48];
        snprintf(tail, sizeof(tail), " [status=%lu, asked %lu]", status, static_cast<unsigned long>(size));
        logData("RX FT_Read", buffer, *received, tail);
    } else if (status) {
        logLine("FT_Read asked %lu -> status=%lu", static_cast<unsigned long>(size), status);
    }
    return status;
}

EXPORT Status CALL FT_Write(Handle handle, void *buffer, DWORD size, DWORD *written) {
    // Logged before the call: what the software handed to the cable, even if the call then fails.
    logData("TX FT_Write", buffer, size, "");
    Status status = REAL(FT_Write, Status(CALL *)(Handle, void *, DWORD, DWORD *))(handle, buffer, size, written);
    if (status || (written && *written != size)) {
        logLine("FT_Write -> status=%lu written=%lu of %lu",
                status,
                written ? static_cast<unsigned long>(*written) : 0UL,
                static_cast<unsigned long>(size));
    }
    return status;
}

#define LOGGED_HANDLE_ONLY(name)                                       \
    EXPORT Status CALL name(Handle handle) {                           \
        Status status = REAL(name, Status(CALL *)(Handle))(handle);    \
        logLine(#name " -> status=%lu", status);                       \
        return status;                                                 \
    }
LOGGED_HANDLE_ONLY(FT_ResetDevice)
LOGGED_HANDLE_ONLY(FT_ResetPort)
LOGGED_HANDLE_ONLY(FT_CyclePort)
LOGGED_HANDLE_ONLY(FT_SetDtr)
LOGGED_HANDLE_ONLY(FT_ClrDtr)
LOGGED_HANDLE_ONLY(FT_SetRts)
LOGGED_HANDLE_ONLY(FT_ClrRts)
LOGGED_HANDLE_ONLY(FT_SetBreakOn)
LOGGED_HANDLE_ONLY(FT_SetBreakOff)

EXPORT Status CALL FT_SetBaudRate(Handle handle, ULONG baud) {
    Status status = REAL(FT_SetBaudRate, Status(CALL *)(Handle, ULONG))(handle, baud);
    logLine("FT_SetBaudRate %lu -> status=%lu", baud, status);
    return status;
}

EXPORT Status CALL FT_SetDivisor(Handle handle, USHORT divisor) {
    Status status = REAL(FT_SetDivisor, Status(CALL *)(Handle, USHORT))(handle, divisor);
    logLine("FT_SetDivisor %u -> status=%lu", divisor, status);
    return status;
}

EXPORT Status CALL FT_SetDataCharacteristics(Handle handle, UCHAR bits, UCHAR stop, UCHAR parity) {
    Status status = REAL(FT_SetDataCharacteristics, Status(CALL *)(Handle, UCHAR, UCHAR, UCHAR))(handle, bits, stop, parity);
    logLine("FT_SetDataCharacteristics bits=%u stop=%u parity=%u -> status=%lu", bits, stop, parity, status);
    return status;
}

EXPORT Status CALL FT_SetFlowControl(Handle handle, USHORT flow, UCHAR on, UCHAR off) {
    Status status = REAL(FT_SetFlowControl, Status(CALL *)(Handle, USHORT, UCHAR, UCHAR))(handle, flow, on, off);
    logLine("FT_SetFlowControl 0x%X xon=0x%02X xoff=0x%02X -> status=%lu", flow, on, off, status);
    return status;
}

EXPORT Status CALL FT_SetChars(Handle handle, UCHAR a, UCHAR b, UCHAR c, UCHAR d) {
    Status status = REAL(FT_SetChars, Status(CALL *)(Handle, UCHAR, UCHAR, UCHAR, UCHAR))(handle, a, b, c, d);
    logLine("FT_SetChars %02X %02X %02X %02X -> status=%lu", a, b, c, d, status);
    return status;
}

EXPORT Status CALL FT_Purge(Handle handle, ULONG mask) {
    Status status = REAL(FT_Purge, Status(CALL *)(Handle, ULONG))(handle, mask);
    logLine("FT_Purge mask=%lu (1=rx, 2=tx) -> status=%lu", mask, status);
    return status;
}

EXPORT Status CALL FT_SetTimeouts(Handle handle, ULONG read, ULONG write) {
    Status status = REAL(FT_SetTimeouts, Status(CALL *)(Handle, ULONG, ULONG))(handle, read, write);
    logLine("FT_SetTimeouts read=%lu write=%lu ms -> status=%lu", read, write, status);
    return status;
}

EXPORT Status CALL FT_SetLatencyTimer(Handle handle, UCHAR milliseconds) {
    Status status = REAL(FT_SetLatencyTimer, Status(CALL *)(Handle, UCHAR))(handle, milliseconds);
    logLine("FT_SetLatencyTimer %u ms -> status=%lu", milliseconds, status);
    return status;
}

EXPORT Status CALL FT_SetBitMode(Handle handle, UCHAR mask, UCHAR mode) {
    Status status = REAL(FT_SetBitMode, Status(CALL *)(Handle, UCHAR, UCHAR))(handle, mask, mode);
    logLine("FT_SetBitMode mask=0x%02X mode=0x%02X -> status=%lu", mask, mode, status);
    return status;
}

EXPORT Status CALL FT_SetUSBParameters(Handle handle, ULONG in, ULONG out) {
    Status status = REAL(FT_SetUSBParameters, Status(CALL *)(Handle, ULONG, ULONG))(handle, in, out);
    logLine("FT_SetUSBParameters in=%lu out=%lu -> status=%lu", in, out, status);
    return status;
}

EXPORT Status CALL FT_SetDeadmanTimeout(Handle handle, ULONG timeout) {
    Status status = REAL(FT_SetDeadmanTimeout, Status(CALL *)(Handle, ULONG))(handle, timeout);
    logLine("FT_SetDeadmanTimeout %lu -> status=%lu", timeout, status);
    return status;
}

EXPORT Status CALL FT_ListDevices(void *first, void *second, DWORD flags) {
    Status status = REAL(FT_ListDevices, Status(CALL *)(void *, void *, DWORD))(first, second, flags);
    logLine("FT_ListDevices flags=0x%lX -> status=%lu", flags, status);
    return status;
}

// EEPROM writes change the cable's stored identity and settings. They go through unchanged and are
// marked so they stand out in the log.
EXPORT Status CALL FT_EraseEE(Handle handle) {
    logLine("EEPROM WRITE FT_EraseEE");
    return REAL(FT_EraseEE, Status(CALL *)(Handle))(handle);
}

EXPORT Status CALL FT_WriteEE(Handle handle, DWORD offset, WORD value) {
    logLine("EEPROM WRITE FT_WriteEE offset=%lu value=0x%04X", offset, value);
    return REAL(FT_WriteEE, Status(CALL *)(Handle, DWORD, WORD))(handle, offset, value);
}

EXPORT Status CALL FT_EE_Program(Handle handle, void *data) {
    logLine("EEPROM WRITE FT_EE_Program data=%p", data);
    return REAL(FT_EE_Program, Status(CALL *)(Handle, void *))(handle, data);
}

EXPORT Status CALL FT_EE_ProgramEx(Handle handle, void *data, char *a, char *b, char *c, char *d) {
    logLine("EEPROM WRITE FT_EE_ProgramEx data=%p", data);
    return REAL(FT_EE_ProgramEx, Status(CALL *)(Handle, void *, char *, char *, char *, char *))(handle, data, a, b, c, d);
}

EXPORT Status CALL FT_EE_UAWrite(Handle handle, unsigned char *data, DWORD size) {
    logData("EEPROM WRITE FT_EE_UAWrite", data, size, "");
    return REAL(FT_EE_UAWrite, Status(CALL *)(Handle, unsigned char *, DWORD))(handle, data, size);
}

// The Win32-style API. The same data and settings, with overlapped I/O: a read that is still
// pending when FT_W32_ReadFile returns is logged when FT_W32_GetOverlappedResult completes it.
EXPORT Handle CALL FT_W32_CreateFile(const char *name, DWORD access, DWORD share, void *security, DWORD disposition, DWORD flags, Handle templateFile) {
    Handle handle = REAL(FT_W32_CreateFile, Handle(CALL *)(const char *, DWORD, DWORD, void *, DWORD, DWORD, Handle))(
        name, access, share, security, disposition, flags, templateFile);
    logLine("FT_W32_CreateFile \"%s\" flags=0x%lX -> handle=%p",
            (flags & 4) ? "" : (name ? name : ""), // FT_OPEN_BY_LOCATION: not a string
            flags,
            handle);
    return handle;
}

EXPORT BOOL CALL FT_W32_CloseHandle(Handle handle) {
    BOOL result = REAL(FT_W32_CloseHandle, BOOL(CALL *)(Handle))(handle);
    logLine("FT_W32_CloseHandle %p -> %d", handle, result);
    return result;
}

EXPORT BOOL CALL FT_W32_ReadFile(Handle handle, void *buffer, DWORD size, DWORD *received, void *overlapped) {
    BOOL result = REAL(FT_W32_ReadFile, BOOL(CALL *)(Handle, void *, DWORD, DWORD *, void *))(handle, buffer, size, received, overlapped);
    if (result) {
        if (received && *received) {
            logData("RX FT_W32_ReadFile", buffer, *received, "");
        }
    } else if (overlapped && w32LastError(handle) == ERROR_IO_PENDING) {
        EnterCriticalSection(&logLock);
        Pending *slot = findPending(overlapped);
        if (!slot) {
            slot = findPending(NULL);
        }
        if (slot) {
            slot->overlapped = overlapped;
            slot->buffer = static_cast<unsigned char *>(buffer);
            slot->size = size;
        }
        LeaveCriticalSection(&logLock);
    }
    return result;
}

EXPORT BOOL CALL FT_W32_WriteFile(Handle handle, void *buffer, DWORD size, DWORD *written, void *overlapped) {
    logData("TX FT_W32_WriteFile", buffer, size, "");
    return REAL(FT_W32_WriteFile, BOOL(CALL *)(Handle, void *, DWORD, DWORD *, void *))(handle, buffer, size, written, overlapped);
}

EXPORT BOOL CALL FT_W32_GetOverlappedResult(Handle handle, void *overlapped, DWORD *transferred, BOOL wait) {
    BOOL result = REAL(FT_W32_GetOverlappedResult, BOOL(CALL *)(Handle, void *, DWORD *, BOOL))(handle, overlapped, transferred, wait);
    if (result && transferred) {
        EnterCriticalSection(&logLock);
        Pending *slot = findPending(overlapped);
        unsigned char *buffer = slot ? slot->buffer : NULL;
        if (slot) {
            slot->overlapped = NULL;
        }
        LeaveCriticalSection(&logLock);
        if (buffer && *transferred) {
            logData("RX FT_W32_ReadFile (completed)", buffer, *transferred, "");
        }
    }
    return result;
}

EXPORT BOOL CALL FT_W32_SetCommState(Handle handle, void *dcb) {
    // FTDCB starts like DCB: length, then the baud rate.
    DWORD baud = dcb ? reinterpret_cast<DWORD *>(dcb)[1] : 0;
    BOOL result = REAL(FT_W32_SetCommState, BOOL(CALL *)(Handle, void *))(handle, dcb);
    logLine("FT_W32_SetCommState baud=%lu -> %d", baud, result);
    return result;
}

EXPORT BOOL CALL FT_W32_SetCommTimeouts(Handle handle, void *timeouts) {
    const DWORD *t = static_cast<const DWORD *>(timeouts);
    BOOL result = REAL(FT_W32_SetCommTimeouts, BOOL(CALL *)(Handle, void *))(handle, timeouts);
    if (t) {
        logLine("FT_W32_SetCommTimeouts interval=%lu readMul=%lu readConst=%lu writeMul=%lu writeConst=%lu -> %d",
                t[0], t[1], t[2], t[3], t[4], result);
    }
    return result;
}

EXPORT BOOL CALL FT_W32_PurgeComm(Handle handle, DWORD flags) {
    BOOL result = REAL(FT_W32_PurgeComm, BOOL(CALL *)(Handle, DWORD))(handle, flags);
    logLine("FT_W32_PurgeComm 0x%lX -> %d", flags, result);
    return result;
}

EXPORT BOOL CALL FT_W32_EscapeCommFunction(Handle handle, DWORD function) {
    BOOL result = REAL(FT_W32_EscapeCommFunction, BOOL(CALL *)(Handle, DWORD))(handle, function);
    logLine("FT_W32_EscapeCommFunction %lu (3=SETDTR 4=CLRDTR 5=SETRTS 6=CLRRTS) -> %d", function, result);
    return result;
}

namespace {

struct Entry {
    const char *name;
    void **slot;
};

BOOL load(HINSTANCE module) {
    char path[MAX_PATH];
    DWORD length = GetModuleFileNameA(module, path, sizeof(path));
    if (!length || length >= sizeof(path) - 16) {
        return FALSE;
    }
    char *dot = strrchr(path, '.');
    char *slash = strrchr(path, '\\');
    if (!dot || !slash || dot < slash) {
        return FALSE;
    }
    snprintf(moduleTag, sizeof(moduleTag), "%.*s", static_cast<int>(dot - slash - 1), slash + 1);

    char logPath[MAX_PATH];
    snprintf(logPath, sizeof(logPath), "%.*s%s", static_cast<int>(slash - path + 1), path, LOG_NAME);
    logFile = CreateFileA(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);

    snprintf(dot, sizeof(path) - (dot - path), "_real.dll");
    HMODULE real = LoadLibraryA(path);
    if (!real) {
        logLine("cannot load the real library %s (error %lu)", path, GetLastError());
        return FALSE;
    }
#define ENTRY(name) {#name, &p_##name},
    const Entry entries[] = {ALL_LIST(ENTRY)};
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        *entries[i].slot = reinterpret_cast<void *>(GetProcAddress(real, entries[i].name));
        if (!*entries[i].slot) {
            logLine("the real library has no %s", entries[i].name);
        }
    }
    logLine("capture shim loaded, real library %s", path);
    return TRUE;
}

} // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        InitializeCriticalSection(&logLock);
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&startCount);
        return load(module);
    }
    if (reason == DLL_PROCESS_DETACH && logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(logFile);
        logFile = INVALID_HANDLE_VALUE;
    }
    return TRUE;
}
