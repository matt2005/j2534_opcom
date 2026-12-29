// SPDX-License-Identifier: GPL-3.0-only
// A stand-in for FTDI's libftd2xx.so for the host tests of the D2XX transport (make D2XX=1 test). It
// presents one cable. The host end of a socketpair is what FT_Read and FT_Write use; the test drives
// the other end through fake_ftd2xx_device_fd. Only the calls the driver makes are implemented, and the
// status codes are the ones ftd2xx.h defines for them.
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

typedef uint32_t DWORD;
typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef void *FT_HANDLE;
typedef ULONG FT_STATUS;

#define FT_OK 0
#define FT_DEVICE_NOT_FOUND 2
#define FT_IO_ERROR 4

static int host_fd = -1;
static int device_fd = -1;
static DWORD latency_ms;
static int opened;

__attribute__((constructor)) static void createLink(void) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0) {
        host_fd = pair[0];
        device_fd = pair[1];
    }
}

// The test's end of the link: it writes the bytes the cable would send, and reads what the host wrote.
int fake_ftd2xx_device_fd(void) {
    return device_fd;
}

// The last latency timer the driver set, in milliseconds.
int fake_ftd2xx_latency(void) {
    return (int)latency_ms;
}

FT_STATUS FT_CreateDeviceInfoList(DWORD *count) {
    *count = 1;
    return FT_OK;
}

FT_STATUS FT_GetDeviceInfoDetail(DWORD index, DWORD *flags, DWORD *type, DWORD *id, DWORD *location,
                                 char *serial, char *description, FT_HANDLE *handle) {
    if (index != 0) {
        return FT_DEVICE_NOT_FOUND;
    }
    *flags = opened ? 1 : 0;
    *type = 0;
    *id = 0x04034F50; // USB 0403:4F50
    *location = 0;
    strcpy(serial, "FAKE0001");
    strcpy(description, "Fake OP-COM USB V2");
    if (handle) {
        *handle = NULL;
    }
    return FT_OK;
}

FT_STATUS FT_Open(int index, FT_HANDLE *handle) {
    if (index != 0) {
        return FT_DEVICE_NOT_FOUND;
    }
    opened = 1;
    *handle = (FT_HANDLE)1;
    return FT_OK;
}

FT_STATUS FT_Close(FT_HANDLE handle) {
    (void)handle;
    opened = 0;
    return FT_OK;
}

FT_STATUS FT_Read(FT_HANDLE handle, void *data, DWORD size, DWORD *done) {
    (void)handle;
    ssize_t count = read(host_fd, data, size);
    if (count < 0) {
        return FT_IO_ERROR;
    }
    *done = (DWORD)count;
    return FT_OK;
}

FT_STATUS FT_Write(FT_HANDLE handle, void *data, DWORD size, DWORD *done) {
    (void)handle;
    ssize_t count = write(host_fd, data, size);
    if (count < 0) {
        return FT_IO_ERROR;
    }
    *done = (DWORD)count;
    return FT_OK;
}

FT_STATUS FT_GetQueueStatus(FT_HANDLE handle, DWORD *waiting) {
    (void)handle;
    int count = 0;
    if (ioctl(host_fd, FIONREAD, &count)) {
        return FT_IO_ERROR;
    }
    *waiting = (DWORD)count;
    return FT_OK;
}

FT_STATUS FT_SetLatencyTimer(FT_HANDLE handle, UCHAR milliseconds) {
    (void)handle;
    latency_ms = milliseconds;
    return FT_OK;
}

FT_STATUS FT_SetBaudRate(FT_HANDLE handle, ULONG baud) {
    (void)handle;
    (void)baud;
    return FT_OK;
}

FT_STATUS FT_SetDataCharacteristics(FT_HANDLE handle, UCHAR bits, UCHAR stop, UCHAR parity) {
    (void)handle;
    (void)bits;
    (void)stop;
    (void)parity;
    return FT_OK;
}

FT_STATUS FT_SetFlowControl(FT_HANDLE handle, USHORT flow, UCHAR on, UCHAR off) {
    (void)handle;
    (void)flow;
    (void)on;
    (void)off;
    return FT_OK;
}

FT_STATUS FT_SetTimeouts(FT_HANDLE handle, ULONG read, ULONG write) {
    (void)handle;
    (void)read;
    (void)write;
    return FT_OK;
}

FT_STATUS FT_SetDtr(FT_HANDLE handle) {
    (void)handle;
    return FT_OK;
}

FT_STATUS FT_SetRts(FT_HANDLE handle) {
    (void)handle;
    return FT_OK;
}

FT_STATUS FT_Purge(FT_HANDLE handle, ULONG mask) {
    (void)handle;
    (void)mask;
    return FT_OK;
}
