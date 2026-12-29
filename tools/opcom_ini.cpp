// SPDX-License-Identifier: GPL-3.0-only
#include "opcom_ini.h"
#include <vector>

namespace {

std::string trim(const std::string &text) {
    size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

// True when the line is a [section] header; name receives the section's name.
bool sectionHeader(const std::string &line, std::string &name) {
    std::string trimmed = trim(line);
    if (trimmed.size() < 2 || trimmed[0] != '[' || trimmed[trimmed.size() - 1] != ']') {
        return false;
    }
    name = trim(trimmed.substr(1, trimmed.size() - 2));
    return true;
}

// True when the line is a key=value setting. Comments, blank lines and headers are not settings.
bool setting(const std::string &line, std::string &key, std::string &value) {
    std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#' || trimmed[0] == '[') {
        return false;
    }
    size_t equals = trimmed.find('=');
    if (equals == std::string::npos) {
        return false;
    }
    key = trim(trimmed.substr(0, equals));
    value = trim(trimmed.substr(equals + 1));
    return true;
}

// The text's lines without their '\n'. A final line break does not start an extra empty line.
std::vector<std::string> splitLines(const std::string &text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

std::string joinLines(const std::vector<std::string> &lines, bool finalNewline) {
    std::string text;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) {
            text += '\n';
        }
        text += lines[i];
    }
    if (finalNewline && !lines.empty()) {
        text += '\n';
    }
    return text;
}

// A line read from a CRLF file still ends in '\r' after the split, so the change keeps the file's line ending.
std::string lineEnding(const std::string &line) {
    return !line.empty() && line[line.size() - 1] == '\r' ? "\r" : "";
}

} // namespace

std::string iniValue(const std::string &text, const std::string &section, const std::string &key,
                     const std::string &fallback) {
    std::vector<std::string> lines = splitLines(text);
    std::string current;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string name, found, value;
        if (sectionHeader(lines[i], name)) {
            current = name;
        } else if (current == section && setting(lines[i], found, value) && found == key && !value.empty()) {
            return value;
        }
    }
    return fallback;
}

std::string setIniValue(const std::string &text, const std::string &section, const std::string &key,
                        const std::string &value) {
    std::vector<std::string> lines = splitLines(text);
    bool finalNewline = !text.empty() && text[text.size() - 1] == '\n';
    bool crlf = text.find("\r\n") != std::string::npos;
    bool inSection = false;
    bool sectionFound = false;
    // Where a new key goes: after the section's last setting, or straight after its header.
    size_t insertAt = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string name, found, existing;
        if (sectionHeader(lines[i], name)) {
            if (inSection) {
                break;
            }
            inSection = name == section;
            sectionFound = sectionFound || inSection;
            if (inSection) {
                insertAt = i + 1;
            }
        } else if (inSection && setting(lines[i], found, existing)) {
            if (found == key) {
                lines[i] = key + "=" + value + lineEnding(lines[i]);
                return joinLines(lines, finalNewline);
            }
            insertAt = i + 1;
        }
    }
    std::string eol = crlf ? "\r" : "";
    if (sectionFound) {
        lines.insert(lines.begin() + insertAt, key + "=" + value + eol);
        return joinLines(lines, finalNewline);
    }
    if (!lines.empty() && !trim(lines.back()).empty()) {
        lines.push_back("");
    }
    lines.push_back("[" + section + "]" + eol);
    lines.push_back(key + "=" + value + eol);
    return joinLines(lines, true);
}
