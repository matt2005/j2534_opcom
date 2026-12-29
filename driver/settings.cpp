// SPDX-License-Identifier: GPL-3.0-only
#include "settings.h"
#include <ctype.h>
#include <stdexcept>
#include <stdlib.h>

const void *moduleAnchor = &moduleAnchor;

static std::string setting(const char *section, const char *key, const char *fallback, const std::string &path) {
    return platform::readSetting(path, section, key, fallback);
}

static std::vector<unsigned> parseIds(const std::string &text) {
    std::vector<unsigned> ids;
    size_t position = 0;
    while (position < text.size()) {
        size_t comma = text.find(',', position);
        std::string item = text.substr(position, comma == std::string::npos ? std::string::npos : comma - position);
        position = comma == std::string::npos ? text.size() : comma + 1;
        if (item.find_first_not_of(" \t") == std::string::npos) {
            continue;
        }
        char *end = NULL;
        unsigned long value = strtoul(item.c_str(), &end, 16);
        while (end && (*end == ' ' || *end == '\t')) {
            ++end;
        }
        if (!end || *end || value > 0x7FF) {
            throw std::runtime_error("HwFilterIds must be 11-bit hexadecimal CAN IDs");
        }
        ids.push_back(static_cast<unsigned>(value));
    }
    if (ids.size() > opcom::FILTER_COUNT) {
        throw std::runtime_error("HwFilterIds holds at most 6 IDs");
    }
    return ids;
}

Settings loadSettings() {
    const std::string path = platform::configPath();
    Settings settings;
    settings.name = setting("device", "Name", "OpCom", path);
    // WinUSB is the Windows default. Other platforms have no WinUSB and open the cable on a serial port.
#ifdef _WIN32
    settings.transport = setting("device", "Transport", "winusb", path);
#else
    settings.transport = setting("device", "Transport", "com", path);
#endif
    settings.host = setting("device", "Host", "127.0.0.1", path);
    settings.com = setting("device", "COM", "COM3", path);
    settings.d2xxSerial = setting("device", "D2xxSerial", "", path);
    settings.port = platform::readNumber(path, "device", "Port", 23200);
    settings.baud = platform::readNumber(path, "device", "Baud", 500000);
    settings.replyTimeout = platform::readNumber(path, "device", "ReplyTimeout", 500);
    settings.firmwareMin = setting("opcom", "FirmwareMin", "1.59", path);
    std::string checksum = setting("opcom", "ChecksumMode", "length", path);
    std::string order = setting("opcom", "RxIdByteOrder", "be", path);
    std::string filterText = setting("opcom", "HwFilterIds", "", path);
    size_t first = filterText.find_first_not_of(" 	");
    size_t last = filterText.find_last_not_of(" 	");
    std::string trimmed = first == std::string::npos ? "" : filterText.substr(first, last - first + 1);
    for (size_t i = 0; i < trimmed.size(); ++i) {
        trimmed[i] = static_cast<char>(tolower(static_cast<unsigned char>(trimmed[i])));
    }
    settings.hardwareFilterAll = trimmed == "all";
    if (!settings.hardwareFilterAll) {
        settings.hardwareFilterIds = parseIds(filterText);
    }
    settings.allowTransmit = platform::readNumber(path, "opcom", "AllowTransmit", 0) != 0;
    settings.byteGapUs = platform::readNumber(path, "opcom", "ByteGapUs", 500);
    settings.logBusFrames = platform::readNumber(path, "logging", "BusFrames", 0) != 0;
    settings.d2xxLatencyMs = platform::readNumber(path, "opcom", "D2xxLatencyMs", platform::D2XX_DEFAULT_LATENCY_MS);

    bool validName = !settings.name.empty() && settings.name.size() <= 79;
    bool validTimeout = settings.replyTimeout >= 50 && settings.replyTimeout <= 10000;
    bool validPort = settings.port > 0 && settings.port <= 65535;
    bool validTransport = settings.transport == "tcp" || settings.transport == "com" ||
                          settings.transport == "d2xx" || settings.transport == "winusb";
    if (!validName || !validTimeout || !validPort || !validTransport || !settings.baud) {
        throw std::runtime_error("invalid opcom.ini settings");
    }
    for (size_t i = 0; i < settings.name.size(); ++i) {
        if ((unsigned char)settings.name[i] < 32 || (unsigned char)settings.name[i] > 126) {
            throw std::runtime_error("device name must be ASCII");
        }
    }
    if (settings.byteGapUs > 5000) {
        throw std::runtime_error("ByteGapUs must be 0 to 5000");
    }
    if (settings.d2xxLatencyMs < 1 || settings.d2xxLatencyMs > 255) {
        throw std::runtime_error("D2xxLatencyMs must be 1 to 255");
    }
    if (settings.firmwareMin.find('.') == std::string::npos) {
        throw std::runtime_error("FirmwareMin must look like 1.59");
    }
    if (checksum == "length") {
        settings.checksum = opcom::ChecksumWithLength;
    } else if (checksum == "payload") {
        settings.checksum = opcom::ChecksumPayloadOnly;
    } else {
        throw std::runtime_error("ChecksumMode must be length or payload");
    }
    if (order == "be") {
        settings.idOrder = opcom::IdBigEndian;
    } else if (order == "le") {
        settings.idOrder = opcom::IdLittleEndian;
    } else {
        throw std::runtime_error("RxIdByteOrder must be be or le");
    }
    return settings;
}
