#pragma once

#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#if defined(__linux__)
#include "runtime/linux_gamepad_mappings.h"
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace ps2pad {

inline constexpr size_t kGamepadMappingsLimit = 1024 * 1024;

inline std::optional<std::string> readGamepadMappings(const std::filesystem::path &path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0 || size > static_cast<std::streamoff>(kGamepadMappingsLimit))
        return std::nullopt;
    std::string text(static_cast<size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size())))
        return std::nullopt;
    return text;
}

inline std::filesystem::path gamepadMappingsPath(const char *variable)
{
#ifdef _WIN32
    const std::string name(variable);
    if (const wchar_t *path = _wgetenv(std::wstring(name.begin(), name.end()).c_str()))
        return path;
#else
    if (const char *path = std::getenv(variable))
        return path;
#endif
    return {};
}

inline void loadGamepadMappings(const std::filesystem::path &database = {},
                                const std::filesystem::path &profile = {})
{
#if defined(__linux__)
    // Linux community mappings use GLFW's GUID (without SDL's name CRC).
    glfwUpdateGamepadMappings(kLinuxMappings);
    glfwUpdateGamepadMappings(
        "03000000373500004110000011010000,Zikway HID gamepad,"
        "a:b0,b:b1,x:b3,y:b4,back:b10,guide:b12,start:b11,"
        "leftstick:b13,rightstick:b14,leftshoulder:b6,rightshoulder:b7,"
        "dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
        "leftx:a0,lefty:a1,rightx:a2,righty:a3,"
        "lefttrigger:a5,righttrigger:a4,platform:Linux,");
#endif
    const auto loadFile = [](const std::filesystem::path &path) {
        if (!path.empty())
            if (const auto text = readGamepadMappings(path))
                glfwUpdateGamepadMappings(text->c_str());
    };
    loadFile(database.empty() ? gamepadMappingsPath("PS2X_GAMEPAD_DATABASE") : database);
    const auto custom = gamepadMappingsPath("PS2X_GAMEPAD_MAPPINGS");
    loadFile(custom);
    if (profile != custom)
        loadFile(profile);
    if (const char *text = std::getenv("SDL_GAMECONTROLLERCONFIG"))
        glfwUpdateGamepadMappings(text);
}

} // namespace ps2pad
