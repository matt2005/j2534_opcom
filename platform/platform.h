// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../include/j2534_types.h"
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstring>
#include <string>

// Windows file names of the two libraries. The width is part of the name so the 32- and 64-bit
// packages can share one install folder. Other hosts only quote the 32-bit name in messages.
#if defined(_WIN64)
#define OPCOM_NATIVE_DLL "opcom64.dll"
#define OPCOM_LEGACY_DLL "odc40464.dll"
#else
#define OPCOM_NATIVE_DLL "opcom32.dll"
#define OPCOM_LEGACY_DLL "odc40432.dll"
#endif

namespace platform {

// The D2XX latency timer the driver sets unless D2xxLatencyMs says otherwise. The original OP-COM software uses 1.
const unsigned D2XX_DEFAULT_LATENCY_MS = 2;
using Library = void *;

uint32_t milliseconds();
// Monotonic microseconds, wrapping at 32 bits; the J2534 message timestamp.
uint32_t microseconds();
void sleepMs(uint32_t duration);
// Waits for the given microseconds by spinning on microseconds(). Sleep() cannot do this: on Windows
// it can last 1 to 15 ms.
void pauseMicros(uint32_t duration);

// The OP-COM cable rejects a frame whose bytes arrive back to back (it answers 7F 7F xx), so a frame
// goes out one byte per write with a pause after each byte but the last. writeOne and pause are
// parameters so the pacing can be tested without a transport (docs/opcom-protocol.md, Framing).
template <class WriteOne, class Pause>
void writePacedWith(const unsigned char *data, size_t size, uint32_t gapUs, WriteOne writeOne, Pause pause) {
    for (size_t i = 0; i < size; ++i) {
        writeOne(data[i]);
        if (gapUs && i + 1 < size) {
            pause(gapUs);
        }
    }
}
uint32_t remaining(uint32_t deadline);
// Like remaining(), but 0 instead of an exception once the deadline has passed.
uint32_t timeLeft(uint32_t deadline);
uint32_t processId();
uint32_t threadId();
void utcTimestamp(char *text, size_t capacity);

class ErrorPreserver {
    unsigned long saved_;

  public:
    ErrorPreserver();
    ~ErrorPreserver();
};

int format(char *text, size_t capacity, const char *pattern, ...)
    __attribute__((format(printf, 3, 4)));
int formatV(char *text, size_t capacity, const char *pattern, va_list arguments);
void copyText(char *destination, size_t capacity, const char *source);
bool readValue(const J2534_ULONG *source, J2534_ULONG &value);
void appendLog(const char *path, const char *line, uint32_t maximumBytes);

std::string moduleDirectory(const void *anchor);
bool fileExists(const std::string &path);
std::string absolutePath(const std::string &path);
bool createDirectories(const std::string &path);
std::string systemConfigPath();
std::string userLogDirectory();
// Select the explicit override or system file; the selected file must exist.
std::string selectConfigPath(const std::string &overridePath, const std::string &systemPath);
std::string configPath();
std::string configWritePath();
std::string logDirectory(const std::string &libraryDirectory);
std::string logDirectory(const void *anchor);
std::string readSetting(const std::string &path,
                        const char *section,
                        const char *key,
                        const char *fallback);
unsigned readNumber(const std::string &path,
                    const char *section,
                    const char *key,
                    unsigned fallback);
Library openLibrary(const std::string &path);
void *findSymbol(Library library, const char *name);
void closeLibrary(Library library);
const char *nativeLibraryName();

// FTDI D2XX, shared by Windows and Linux (platform/d2xx.cpp). Linux needs LINUX_D2XX=1 at build time.
// loadD2xxLibrary is per platform and throws when the library is missing.
Library loadD2xxLibrary();
void *d2xxOpen(const std::string &serial, unsigned baud, unsigned latencyMs);
void d2xxClose(void *handle);
bool d2xxAlive(void *handle);
size_t d2xxReadSome(void *handle, unsigned char *data, size_t max, uint32_t timeoutMs);
uint32_t d2xxTransfer(void *handle, unsigned char *data, size_t size, uint32_t timeout, bool writing);

// A plain, non-recursive lock.
class Mutex {
    void *handle_;

  public:
    Mutex();
    ~Mutex();
    void lock();
    void unlock();
    Mutex(const Mutex &) = delete;
    Mutex &operator=(const Mutex &) = delete;
};

class MutexLock {
    Mutex &mutex_;

  public:
    explicit MutexLock(Mutex &mutex)
        : mutex_(mutex) {
        mutex_.lock();
    }
    ~MutexLock() {
        mutex_.unlock();
    }
    MutexLock(const MutexLock &) = delete;
    MutexLock &operator=(const MutexLock &) = delete;
};

// Counts posts, so one given before the wait begins is not lost.
class Semaphore {
    void *handle_;

  public:
    Semaphore();
    ~Semaphore();
    void post();
    void wait();
    // True when a post was taken, false when the time ran out first.
    bool waitFor(uint32_t timeoutMs);
    Semaphore(const Semaphore &) = delete;
    Semaphore &operator=(const Semaphore &) = delete;
};

// One worker thread. The MinGW win32 thread model has no std::thread, so this wraps the OS call.
class Thread {
    void *handle_;

  public:
    typedef void (*Entry)(void *);
    Thread();
    ~Thread();
    void start(Entry entry, void *argument);
    void join();
    Thread(const Thread &) = delete;
    Thread &operator=(const Thread &) = delete;
};

class Lease {
    intptr_t handle_;

  public:
    Lease();
    ~Lease();
    bool acquire(const std::string &endpoint);
    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;
};

class FtdiCable;
// The WinUSB cable behind Transport=winusb (platform/ftdi_usb.cpp, platform/winusb.cpp). Opens the
// cable's USB device and runs the FTDI setup. Throws when the cable is not there or WinUSB is not built in.
FtdiCable *winusbOpen(const std::string &serial, unsigned baud, unsigned latencyMs);

class Stream {
    intptr_t socket_;
    intptr_t serial_;
    // FTDI D2XX handle (Windows, or Linux built with LINUX_D2XX=1); null when closed.
    void *d2xx_;
    // The WinUSB cable; null when closed.
    FtdiCable *cable_;
    bool winsock_;
    uint32_t transferTcp(unsigned char *data, size_t size, uint32_t timeout, bool writing);
    uint32_t transferCom(unsigned char *data, size_t size, uint32_t timeout, bool writing);
    uint32_t transferCable(unsigned char *data, size_t size, uint32_t timeout, bool writing);
    void transfer(unsigned char *data, size_t size, uint32_t deadline, bool writing);

  public:
    Stream();
    ~Stream();
    void openTcp(const std::string &host, unsigned port, uint32_t timeout);
    void openCom(const std::string &name, unsigned baud);
    // Opens the OP-COM cable through FTDI's D2XX library, for cables whose driver exposes no COM
    // port. An empty serial picks the first unopened cable with USB ID 0403:4F50. Windows, and
    // Linux built with LINUX_D2XX=1. The FTDI latency timer is set to latencyMs (1 to 255) on every open.
    void openD2xx(const std::string &serial, unsigned baud, unsigned latencyMs = D2XX_DEFAULT_LATENCY_MS);
    // Opens the OP-COM cable over WinUSB (Transport=winusb). Same settings as openD2xx; no FTDI library needed.
    void openWinUsb(const std::string &serial, unsigned baud, unsigned latencyMs);
    void close();
    bool alive();
    void write(const unsigned char *data, size_t size, uint32_t deadline);
    // One write per byte, gapUs microseconds apart. The pauses do not count against the deadline.
    void writePaced(const unsigned char *data, size_t size, uint32_t gapUs, uint32_t deadline);
    void read(unsigned char *data, size_t size, uint32_t deadline);
    // Up to max bytes, whatever has arrived. Returns 0 when nothing arrived within timeoutMs and
    // throws when the transport has failed, so a quiet bus and a lost cable stay distinct.
    size_t readSome(unsigned char *data, size_t max, uint32_t timeoutMs);
    void drain(uint32_t duration);
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
};
} // namespace platform
