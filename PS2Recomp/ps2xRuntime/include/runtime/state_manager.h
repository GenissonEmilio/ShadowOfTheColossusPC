#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>
class PS2Runtime;
namespace savestates
{
    constexpr int SlotCount = 6; // 0 quick, 1..5 manual
    enum class Action { Save, Load, Delete };
    struct Slot { bool exists = false; uint64_t bytes = 0; std::string modified; };
    void bind(PS2Runtime *runtime);
    void request(Action action, int slot = 0);
    bool tryRequest(Action action, int slot);
    bool ready();
    bool busy();
    std::string status();
    std::array<Slot, SlotCount> slots();
    std::filesystem::path directory();
    uint32_t checksum(std::span<const uint8_t> bytes);
    uint32_t checksum(const std::vector<uint8_t> &bytes);
    // Runtime executor side; not callable from the UI thread.
    bool take(Action &action, int &slot);
    void startSaveWrite(std::function<void()> write);
    void complete(const std::string &message);
    // How many states the game has loaded: what the game keeps outside its
    // memory notices a load by this changing.
    uint64_t loads();
    void noteLoaded();
}
