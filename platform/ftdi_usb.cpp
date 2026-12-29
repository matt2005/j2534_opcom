// SPDX-License-Identifier: GPL-3.0-only
#include "ftdi_usb.h"
#include "platform.h"
#include <stdexcept>
#include <string.h>

namespace platform {

namespace {
// FT232R vendor requests (FTDI's D2XX and libftdi use the same numbers and values).
const uint8_t SIO_RESET = 0x00;
const uint16_t SIO_RESET_PURGE_RX = 1;
const uint16_t SIO_RESET_PURGE_TX = 2;
const uint8_t SIO_SET_MODEM_CTRL = 0x01;
const uint16_t SIO_SET_DTR_HIGH = 0x0101; // mask 1 in the high byte, value 1 in the low byte
const uint16_t SIO_SET_RTS_HIGH = 0x0202;
const uint16_t SIO_SET_DTR_LOW = 0x0100; // mask 1 in the high byte, value 0 in the low byte
const uint16_t SIO_SET_RTS_LOW = 0x0200;
const uint8_t SIO_SET_FLOW_CTRL = 0x02;
const uint8_t SIO_SET_BAUDRATE = 0x03;
const uint8_t SIO_SET_DATA = 0x04;
const uint16_t SIO_DATA_8N1 = 8; // 8 data bits, no parity, one stop bit
const uint8_t SIO_SET_LATENCY_TIMER = 0x09;

// The FT232R's base clock is 48 MHz divided by 16 for the serial engine.
const unsigned FT232R_BASE_BAUD = 3000000;
const uint32_t SETUP_TIMEOUT_MS = 1000;
const size_t PACKET_SIZE = 64;
const size_t STATUS_BYTES = 2;
} // namespace

FtdiCable::FtdiCable(UsbDevice *device, unsigned baud, unsigned latencyMs)
    : device_(device), failed_(false), closed_(false) {
    try {
        if (!baud || FT232R_BASE_BAUD % baud) {
            throw std::runtime_error("baud rate has no exact FT232R divisor");
        }
        device_->vendorOut(SIO_SET_BAUDRATE, (uint16_t)(FT232R_BASE_BAUD / baud), 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_DATA, SIO_DATA_8N1, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_FLOW_CTRL, 0, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_LATENCY_TIMER, (uint16_t)latencyMs, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_MODEM_CTRL, SIO_SET_DTR_HIGH, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_MODEM_CTRL, SIO_SET_RTS_HIGH, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_RESET, SIO_RESET_PURGE_RX, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_RESET, SIO_RESET_PURGE_TX, 0, SETUP_TIMEOUT_MS);
    } catch (...) {
        delete device_;
        device_ = NULL;
        throw;
    }
}

FtdiCable::~FtdiCable() {
    close();
    delete device_;
}

void FtdiCable::close() {
    if (closed_) {
        return;
    }
    closed_ = true;
    if (!alive()) {
        return;
    }
    try {
        device_->vendorOut(SIO_SET_MODEM_CTRL, SIO_SET_DTR_LOW, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_SET_MODEM_CTRL, SIO_SET_RTS_LOW, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_RESET, SIO_RESET_PURGE_RX, 0, SETUP_TIMEOUT_MS);
        device_->vendorOut(SIO_RESET, SIO_RESET_PURGE_TX, 0, SETUP_TIMEOUT_MS);
    } catch (...) {
        markFailed();
    }
}

// Reads one bulk-in packet and keeps its payload. A status-only packet adds nothing.
void FtdiCable::fill(uint32_t timeoutMs) {
    unsigned char packet[PACKET_SIZE];
    size_t count = 0;
    try {
        count = device_->bulkIn(packet, sizeof(packet), timeoutMs);
    } catch (...) {
        markFailed();
        throw;
    }
    if (count > STATUS_BYTES) {
        pending_.insert(pending_.end(), packet + STATUS_BYTES, packet + count);
    }
}

void FtdiCable::markFailed() {
    platform::MutexLock lock(failedLock_);
    failed_ = true;
}

size_t FtdiCable::read(unsigned char *data, size_t max, uint32_t timeoutMs) {
    uint32_t deadline = milliseconds() + timeoutMs;
    for (;;) {
        if (!pending_.empty()) {
            size_t count = pending_.size() < max ? pending_.size() : max;
            memcpy(data, pending_.data(), count);
            pending_.erase(pending_.begin(), pending_.begin() + count);
            return count;
        }
        int32_t remaining = static_cast<int32_t>(deadline - milliseconds());
        uint32_t left = remaining > 0 ? static_cast<uint32_t>(remaining) : 0;
        fill(left);
        if (pending_.empty() && left == 0) {
            return 0;
        }
    }
}

void FtdiCable::write(const unsigned char *data, size_t size, uint32_t timeoutMs) {
    try {
        device_->bulkOut(data, size, timeoutMs);
    } catch (...) {
        markFailed();
        throw;
    }
}

bool FtdiCable::alive() {
    platform::MutexLock lock(failedLock_);
    return !failed_;
}

void Stream::openWinUsb(const std::string &serial, unsigned baud, unsigned latencyMs) {
    close();
    cable_ = winusbOpen(serial, baud, latencyMs);
}

uint32_t Stream::transferCable(unsigned char *data, size_t size, uint32_t timeout, bool writing) {
    if (writing) {
        cable_->write(data, size, timeout);
        return static_cast<uint32_t>(size);
    }
    size_t done = cable_->read(data, size, timeout);
    if (!done) {
        throw std::runtime_error("USB I/O deadline or disconnect");
    }
    return static_cast<uint32_t>(done);
}

#ifndef _WIN32
// WinUSB exists only on Windows. Windows builds get the real version from platform/winusb.cpp.
FtdiCable *winusbOpen(const std::string &, unsigned, unsigned) {
    throw std::runtime_error("The WinUSB transport is only available on Windows");
}
#endif

} // namespace platform
