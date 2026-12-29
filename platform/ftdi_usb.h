// SPDX-License-Identifier: GPL-3.0-only
// FTDI's FT232R serial protocol over USB. The protocol is OS-neutral and runs against the UsbDevice
// interface, so host tests can drive it without a cable. Windows reaches the cable through WinUSB
// (platform/winusb.cpp); D2XX is a separate transport that needs FTDI's library.
#pragma once
#include "platform.h"
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace platform {

// The USB transfers the cable needs from its host.
class UsbDevice {
  public:
    virtual ~UsbDevice() {}
    // A vendor request to the device with no data stage (bmRequestType 0x40).
    virtual void vendorOut(uint8_t request, uint16_t value, uint16_t index, uint32_t timeoutMs) = 0;
    // One bulk-in transfer of up to size bytes, including the two status bytes. Returns 0 when nothing
    // arrived before timeoutMs.
    virtual size_t bulkIn(unsigned char *data, size_t size, uint32_t timeoutMs) = 0;
    // One bulk-out transfer. Throws when it fails or times out.
    virtual void bulkOut(const unsigned char *data, size_t size, uint32_t timeoutMs) = 0;
};

// The FT232R serial port on a UsbDevice. It takes ownership of the device, including when the constructor
// throws. Each bulk-in packet starts with two modem and line status bytes, which read() strips.
class FtdiCable {
    UsbDevice *device_;
    // Payload received but not yet returned to the caller.
    std::vector<unsigned char> pending_;
    // Set by the transfer that failed. alive() reads it and makes no transfer of its own, because the session's reader
    // thread owns the IN pipe and a second reader would share its OVERLAPPED (platform/winusb.cpp).
    bool failed_;
    platform::Mutex failedLock_;
    // Set once close() has run, so the destructor does not send the close requests a second time.
    bool closed_;
    void fill(uint32_t timeoutMs);
    void markFailed();

  public:
    // Sets the line the same way the D2XX path does: baud, 8N1, no flow control, the latency timer, DTR and
    // RTS asserted, then both buffers purged. Throws when the baud rate has no exact FT232R divisor.
    FtdiCable(UsbDevice *device, unsigned baud, unsigned latencyMs);
    ~FtdiCable();
    FtdiCable(const FtdiCable &) = delete;
    FtdiCable &operator=(const FtdiCable &) = delete;
    // Up to max payload bytes. Returns 0 when nothing arrived before timeoutMs.
    size_t read(unsigned char *data, size_t max, uint32_t timeoutMs);
    // Sends every byte. The caller paces the bytes; the cable needs one byte per transfer.
    void write(const unsigned char *data, size_t size, uint32_t timeoutMs);
    // Clears DTR and RTS and purges both buffers, so the cable is not left with the lines the open set. Runs once,
    // and sends nothing once a transfer has failed. The destructor calls it.
    void close();
    // False once a transfer has failed. Makes no transfer, so it is safe to call from any thread.
    bool alive();
};

} // namespace platform
