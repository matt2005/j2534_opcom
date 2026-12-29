// SPDX-License-Identifier: GPL-3.0-only
// Host tests for the D2XX transport on Linux (make D2XX=1 test). "missing" runs with no FTDI library
// on the loader path and checks the refusal. "present" runs against tests/fake_ftd2xx.c and checks
// the open, the transfers in both directions, the latency timer and the close.
#include "../platform/platform.h"
#include <dlfcn.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

static int failures = 0;

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

// The error the open reports, or an empty string when it succeeds.
static std::string openError(platform::Stream &stream, const std::string &serial) {
    try {
        stream.openD2xx(serial, 500000, 5);
    } catch (const std::runtime_error &error) {
        return error.what();
    }
    return std::string();
}

// The fake's device end, read through the test's own handle to the same library.
typedef int (*DeviceFd)(void);
typedef int (*Latency)(void);

// Waits up to timeoutMs for the device end to have bytes, then reads them.
static size_t deviceRead(int fd, unsigned char *data, size_t size, int timeoutMs) {
    pollfd descriptor = {fd, POLLIN, 0};
    if (poll(&descriptor, 1, timeoutMs) <= 0) {
        return 0;
    }
    ssize_t count = read(fd, data, size);
    return count > 0 ? static_cast<size_t>(count) : 0;
}

static void runMissing() {
    // Nothing is on the loader path, so the transport must say the library is missing.
    platform::Stream stream;
    std::string error = openError(stream, "");
    CHECK(error.find("libftd2xx.so is not installed") != std::string::npos);
    CHECK(!stream.alive());
}

static void runPresent() {
    void *library = dlopen("libftd2xx.so", RTLD_NOW);
    CHECK(library != NULL);
    if (!library) {
        return;
    }
    DeviceFd deviceFd = reinterpret_cast<DeviceFd>(dlsym(library, "fake_ftd2xx_device_fd"));
    Latency latency = reinterpret_cast<Latency>(dlsym(library, "fake_ftd2xx_latency"));
    CHECK(deviceFd != NULL && latency != NULL);
    if (!deviceFd || !latency) {
        return;
    }
    int device = deviceFd();

    {
        // A serial that is not on the link is refused with the cable not found.
        platform::Stream stream;
        std::string error = openError(stream, "NOPE");
        CHECK(error.find("no OP-COM cable found through D2XX") != std::string::npos);
    }

    platform::Stream stream;
    CHECK(openError(stream, "").empty());
    CHECK(stream.alive());
    CHECK(latency() == 5);

    // Host to cable: the bytes written arrive at the device end, in order.
    const unsigned char outgoing[4] = {0x01, 0x02, 0x03, 0x04};
    stream.write(outgoing, sizeof(outgoing), platform::milliseconds() + 1000);
    unsigned char seen[8] = {};
    size_t received = deviceRead(device, seen, sizeof(seen), 1000);
    CHECK(received == sizeof(outgoing));
    CHECK(memcmp(seen, outgoing, sizeof(outgoing)) == 0);

    // Cable to host, through readSome: the bytes the device sent come back.
    const char incoming[] = "abc";
    CHECK(write(device, incoming, 3) == 3);
    unsigned char buffer[16] = {};
    CHECK(stream.readSome(buffer, sizeof(buffer), 1000) == 3);
    CHECK(memcmp(buffer, incoming, 3) == 0);

    // Nothing waiting: readSome gives up after its timeout with no bytes.
    CHECK(stream.readSome(buffer, sizeof(buffer), 20) == 0);

    // Cable to host, through read: the transfer waits for the exact count.
    CHECK(write(device, "xy", 2) == 2);
    unsigned char pair[2] = {};
    stream.read(pair, sizeof(pair), platform::milliseconds() + 1000);
    CHECK(memcmp(pair, "xy", 2) == 0);

    stream.close();
    CHECK(!stream.alive());
}

int main(int argc, char **argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "missing") {
        runMissing();
    } else if (mode == "present") {
        runPresent();
    } else {
        fprintf(stderr, "usage: d2xx_test missing|present\n");
        return 2;
    }
    if (failures) {
        fprintf(stderr, "d2xx_test %s: %d failed\n", mode.c_str(), failures);
        return 1;
    }
    printf("d2xx_test %s: all checks passed\n", mode.c_str());
    return 0;
}
