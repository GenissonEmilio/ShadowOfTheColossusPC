#pragma once

#include "runtime/desktop_gamepad_mappings.h"
#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOUSER
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace controller_setup {

inline bool matchesGuid(std::string_view line, std::string_view guid)
{
    return line.size() > guid.size() && line[guid.size()] == ',' &&
        std::equal(guid.begin(), guid.end(), line.begin(), [](unsigned char a, unsigned char b) {
            return std::tolower(a) == std::tolower(b);
        });
}

inline bool hasProfile(std::string_view content, std::string_view guid)
{
    while (!content.empty()) {
        const auto end = content.find('\n');
        if (matchesGuid(content.substr(0, end), guid)) return true;
        if (end == content.npos) break;
        content.remove_prefix(end + 1);
    }
    return false;
}

inline bool saveProfile(const std::filesystem::path &file, std::string_view guid, std::string_view mapping)
{
    std::string content;
    bool replaced = false;
    if (std::filesystem::exists(file)) {
        const auto previous = ps2pad::readGamepadMappings(file);
        if (!previous)
            throw std::runtime_error("Cannot read the existing controller profile or it exceeds 1 MiB.");
        for (std::string_view remaining(*previous); !remaining.empty();) {
            const auto end = remaining.find('\n');
            const auto line = remaining.substr(0, end == remaining.npos ? end : end + 1);
            if (matchesGuid(line, guid)) replaced = true;
            else content.append(line);
            remaining.remove_prefix(line.size());
        }
    }
    if (mapping.empty()) {
        if (!replaced) return false;
    } else {
        if (!content.empty() && content.back() != '\n') content += '\n';
        content += mapping;
        content += '\n';
    }
    if (content.size() > ps2pad::kGamepadMappingsLimit)
        throw std::runtime_error("The controller profile would exceed 1 MiB.");

    std::filesystem::create_directories(file.parent_path());
    auto temporary = file;
#ifdef _WIN32
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
#else
    temporary += ".tmp-" + std::to_string(getpid());
#endif
    try {
        std::ofstream out(temporary, std::ios::binary);
        out << content;
        out.close();
        if (!out) throw std::runtime_error("Cannot write the temporary controller profile.");
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
#else
        std::filesystem::rename(temporary, file);
#endif
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
    return true;
}

} // namespace controller_setup
