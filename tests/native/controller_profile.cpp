// ROM-free check for the controller setup file operations. No window or joystick is needed.
#include "../../tools/linux/controller_profile.h"
#include <cstdio>
#include <vector>

static std::vector<std::string> loaded;

int glfwUpdateGamepadMappings(const char *mapping)
{
    loaded.emplace_back(mapping);
    return GLFW_TRUE;
}

static void check(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}

static void setDatabase(const std::filesystem::path &path)
{
#ifdef _WIN32
    check(_wputenv_s(L"PS2X_GAMEPAD_DATABASE", path.c_str()) == 0, "Could not set the Unicode database path.");
    check(_wputenv_s(L"PS2X_GAMEPAD_MAPPINGS", L"") == 0, "Could not clear the mapping path.");
    check(_putenv_s("SDL_GAMECONTROLLERCONFIG", "environment") == 0, "Could not set the SDL mapping.");
#else
    check(setenv("PS2X_GAMEPAD_DATABASE", path.c_str(), 1) == 0, "Could not set the database path.");
    check(unsetenv("PS2X_GAMEPAD_MAPPINGS") == 0, "Could not clear the mapping path.");
    check(setenv("SDL_GAMECONTROLLERCONFIG", "environment", 1) == 0, "Could not set the SDL mapping.");
#endif
}

int main()
{
    const auto directory = std::filesystem::temp_directory_path() / std::filesystem::path(u8"SotC controle 日本 é") /
#ifdef _WIN32
        std::to_wstring(GetCurrentProcessId());
#else
        std::to_string(getpid());
#endif
    const auto profile = directory / "profile.txt";
    const auto database = directory / "database.txt";
    constexpr std::string_view firstGuid = "03000000edfe00000199000007010000";
    constexpr std::string_view secondGuid = "03000000edfe00000299000007010000";
    const std::string initial = std::string(firstGuid) + ",First fixture,a:b0,";
    const std::string other = std::string(secondGuid) + ",Unrelated fixture,a:b3,";
    const std::string replacement = std::string(firstGuid) + ",Replacement fixture,a:b1,";
    int result = 0;
    try {
        using controller_setup::saveProfile;
        saveProfile(profile, firstGuid, initial);
        saveProfile(profile, secondGuid, other);
        saveProfile(profile, firstGuid, replacement);
        const std::string expected = other + "\n" + replacement + "\n";
        check(ps2pad::readGamepadMappings(profile) == expected, "Replacing a Unicode profile lost another GUID.");

#ifdef _WIN32
        HANDLE lock = CreateFileW(profile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "Could not lock the existing profile.");
        bool refused = false;
        try {
            saveProfile(profile, firstGuid, initial);
        } catch (const std::system_error &) {
            refused = true;
        }
        CloseHandle(lock);
        check(refused, "A locked profile was replaced.");
        check(ps2pad::readGamepadMappings(profile) == expected, "A failed replacement changed the existing profile.");
#endif
        std::ofstream(database, std::ios::binary) << initial << '\n';
        setDatabase(database);
        ps2pad::loadGamepadMappings({}, profile);
        check(loaded.size() >= 3, "The loader skipped a mapping source.");
        const size_t start = loaded.size() - 3;
        check(loaded[start] == initial + "\n" && loaded[start + 1] == expected && loaded[start + 2] == "environment",
              "Mapping precedence must be database, custom profile, then SDL override.");
        check(controller_setup::hasProfile(expected, firstGuid) &&
              !controller_setup::hasProfile(expected, "03000000edfe00000399000007010000"),
              "The selected controller's saved mapping was not identified.");
        check(saveProfile(profile, firstGuid, {}), "Reset did not remove the selected GUID.");
        check(ps2pad::readGamepadMappings(profile) == other + "\n", "Reset changed another device's mapping.");
        check(!saveProfile(profile, firstGuid, {}), "Reset reported changing a missing mapping.");
        check(ps2pad::readGamepadMappings(profile) == other + "\n", "No-op reset modified the profile.");
        loaded.clear();
        ps2pad::loadGamepadMappings({}, profile);
        check(loaded.size() >= 3 && loaded[loaded.size() - 3] == initial + "\n" &&
              loaded[loaded.size() - 2] == other + "\n", "Reset did not fall back to the database on restart.");
        std::puts("PASS: Unicode controller profiles, replacement, scoped reset and mapping precedence");
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        result = 1;
    }
    std::error_code ignored;
    std::filesystem::remove(database, ignored);
    std::filesystem::remove(profile, ignored);
    std::filesystem::remove(directory, ignored);
    std::filesystem::remove(directory.parent_path(), ignored);
    return result;
}
