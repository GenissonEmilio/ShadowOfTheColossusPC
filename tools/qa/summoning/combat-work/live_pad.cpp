#include "runtime/ps2_pad.h"
#include "runtime/ps2_stats.h"
#include "runtime/state_manager.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string_view>
#include <vector>

namespace {
struct StartupPress {
    uint64_t start, end;
    unsigned buttons;
};

std::vector<StartupPress> startupPresses()
{
    const char *schedule = std::getenv("SOTC_QA_STARTUP_PAD");
    if (!schedule)
        return {};
    std::istringstream entries(schedule);
    std::vector<StartupPress> presses;
    StartupPress press;
    while (entries >> press.start >> press.end >> press.buttons)
        presses.push_back(press);
    return presses;
}

bool enabled(const char *name)
{
    const char *value = std::getenv(name);
    return value && std::string_view(value) == "1";
}

std::filesystem::path checkpointPath(const char *pad)
{
    if (!enabled("SOTC_QA_LIVE_CHECKPOINT") || !enabled("PS2X_HIDDEN_WINDOW"))
        return {};
    const char *states = std::getenv("PS2X_STATE_DIR");
    std::error_code error;
    const auto profile = std::filesystem::current_path(error);
    if (error || !states || profile / "live-pad.txt" != pad || profile / "savestates" != states)
        return {};
    return profile / "live-checkpoint.txt";
}

bool pollCheckpoint(const std::filesystem::path &path, uint64_t now)
{
    static unsigned long long accepted = 0;
    char command[64];
    std::FILE *file = std::fopen(path.c_str(), "r");
    if (!file)
        return false;
    const bool complete = std::fgets(command, sizeof(command), file) &&
                          std::fgetc(file) == EOF && !std::ferror(file);
    std::fclose(file);
    if (!complete)
        return false;

    const std::string_view line(command);
    unsigned long long sequence = 0;
    const auto parsed = std::from_chars(line.data(), line.data() + line.size(), sequence);
    if (parsed.ec != std::errc{} || sequence <= accepted ||
        parsed.ptr == line.data() + line.size() || *parsed.ptr != ' ')
        return false;
    const auto action = line.substr(parsed.ptr - line.data() + 1);
    if (action != "save\n" && action != "load\n")
        return false;

    const bool load = action == "load\n";
    if (!savestates::tryRequest(load ? savestates::Action::Load : savestates::Action::Save, 0))
        return false;
    accepted = sequence;
    std::fprintf(stderr, "[qa-checkpoint] sequence=%llu action=%s vblank=%llu\n",
                 sequence, load ? "load" : "save", static_cast<unsigned long long>(now));
    return load;
}
}

extern "C" bool __real__ZN12PSPadBackend9readStateEiiPhm(
    PSPadBackend *, int, int, uint8_t *, size_t);

extern "C" bool __wrap__ZN12PSPadBackend9readStateEiiPhm(
    PSPadBackend *backend, int port, int slot, uint8_t *data, size_t size)
{
    if (!__real__ZN12PSPadBackend9readStateEiiPhm(backend, port, slot, data, size))
        return false;
    static const char *path = std::getenv("SOTC_QA_LIVE_PAD");
    if (!path || port != 0 || slot != 0)
        return true;
    static const auto checkpoint = checkpointPath(path);
    static const auto startup = checkpoint.empty() ? std::vector<StartupPress>{} : startupPresses();

    struct Command {
        unsigned long long sequence = 0;
        unsigned buttons = 0;
        float lx = 0, ly = 0, rx = 0, ry = 0;
    };
    static Command live;
    static uint64_t polled = std::numeric_limits<uint64_t>::max();
    static uint64_t expires = 0;
    const auto now = ps2_stats::vblanks.load(std::memory_order_relaxed);
    if (now != polled && now % 2 == 0)
    {
        polled = now;
        if (std::FILE *file = std::fopen(path, "r"))
        {
            Command next;
            unsigned duration = 0;
            const int fields = std::fscanf(file, "%llu %u %f %f %f %f %x",
                                           &next.sequence, &duration,
                                           &next.lx, &next.ly, &next.rx, &next.ry, &next.buttons);
            std::fclose(file);
            if (fields == 7 && next.sequence > live.sequence && duration <= 600u && next.buttons <= 0xffffu &&
                std::isfinite(next.lx) && std::isfinite(next.ly) &&
                std::isfinite(next.rx) && std::isfinite(next.ry))
            {
                live = next;
                expires = now + duration;
                std::fprintf(stderr, "[qa-pad] sequence=%llu start=%llu expires=%llu mask=%04x\n",
                             live.sequence, static_cast<unsigned long long>(now),
                             static_cast<unsigned long long>(expires), live.buttons);
            }
        }
        if (!checkpoint.empty() && pollCheckpoint(checkpoint, now))
            expires = 0; // A rewind must not revive a live input.
    }
    if (now < expires)
    {
        const auto axis = [](float value) {
            return static_cast<uint8_t>(std::lround((1.0f + std::clamp(value, -1.0f, 1.0f)) * 127.5f));
        };
        const auto released = static_cast<uint16_t>(~live.buttons);
        data[2] = static_cast<uint8_t>(released);
        data[3] = static_cast<uint8_t>(released >> 8);
        data[4] = axis(live.rx);
        data[5] = axis(live.ry);
        data[6] = axis(live.lx);
        data[7] = axis(live.ly);
    }
    else
    {
        // Derive held buttons from the guest VBlank, including after a rewind.
        unsigned buttons = 0;
        for (const auto &press : startup)
            if (now >= press.start && now < press.end)
                buttons |= press.buttons;
        data[2] &= static_cast<uint8_t>(~buttons);
        data[3] &= static_cast<uint8_t>(~(buttons >> 8));
    }
    return true;
}
