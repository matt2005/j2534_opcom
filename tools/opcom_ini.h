// SPDX-License-Identifier: GPL-3.0-only
// Reads and writes one key of an opcom.ini text. The configuration tool saves its choices through this, so
// the comments and the other settings in the file stay as they were. It has no platform code, so the host
// tests cover it.
#pragma once
#include <string>

// The value of key in [section], or fallback when the key is missing or empty. Comment lines are skipped.
std::string iniValue(const std::string &text, const std::string &section, const std::string &key,
                     const std::string &fallback);

// text with key in [section] set to value. An existing line is replaced in place and keeps its line ending. A
// missing key is added after the last setting of its section, and a missing section is added at the end.
std::string setIniValue(const std::string &text, const std::string &section, const std::string &key,
                        const std::string &value);
