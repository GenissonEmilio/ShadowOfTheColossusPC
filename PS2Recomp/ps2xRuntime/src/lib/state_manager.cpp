#include <atomic>
#include "runtime/state_manager.h"
#include "runtime/ee_scheduler.h"
#include "ps2_runtime.h"
#if defined(__ANDROID__)
#include "runtime/ps2_android_runtime.h"
#endif
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <thread>
#include <utility>
#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/resource.h>
#endif
namespace savestates
{
namespace {
    std::mutex mutex;
    PS2Runtime *active = nullptr;
    bool queued = false, working = false;
    Action pending = Action::Save;
    int selected = 0;
    std::string message;
    struct SaveWriter {
        std::thread thread;
        void wait() { if (thread.joinable()) thread.join(); }
        ~SaveWriter() { wait(); }
    } saveWriter;
}
std::filesystem::path directory()
{
#if defined(_WIN32)
    if (const wchar_t *path = _wgetenv(L"PS2X_STATE_DIR"); path && *path) return path;
#else
    if (const char *path = std::getenv("PS2X_STATE_DIR"); path && *path) return path;
#endif
#if defined(__ANDROID__)
    const auto paths = ps2x::android::launchPaths();
    if (!paths.saveDirectory.empty())
        return std::filesystem::path(paths.saveDirectory).parent_path() / "savestates";
#endif
    return std::filesystem::current_path() / "savestates";
}
void bind(PS2Runtime *runtime)
{
    // The old executor has stopped. The writer may still need the status mutex.
    saveWriter.wait();
    std::lock_guard<std::mutex> lock(mutex);
    active = runtime; queued = working = false; message.clear();
}
void request(Action action, int slot)
{
    tryRequest(action, slot);
}
bool ready()
{
    std::lock_guard<std::mutex> lock(mutex);
    return active != nullptr;
}
bool tryRequest(Action action, int slot)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (!active || slot < 0 || slot >= SlotCount || queued || working) return false;
    pending = action; selected = slot; queued = true;
    message = action == Action::Save ? "Salvando estado…" : action == Action::Load ? "Carregando estado…" : "Removendo estado…";
    active->eeScheduler().notifyStateRequest();
    return true;
}
bool busy() { std::lock_guard<std::mutex> lock(mutex); return queued || working; }
std::string status() { std::lock_guard<std::mutex> lock(mutex); return message; }
bool take(Action &action, int &slot)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (!queued) return false;
    action = pending; slot = selected; queued = false; working = true; return true;
}
void startSaveWrite(std::function<void()> write)
{
    // The executor can take another request only after the previous write completed.
    saveWriter.wait();
    saveWriter.thread = std::thread([write = std::move(write)] {
#if defined(__linux__) && !defined(__ANDROID__)
        // This worker contends with the game on dual-core systems while
        // hashing and writing the archive. Keep the runtime responsive.
        setpriority(PRIO_PROCESS, 0, 5);
#endif
        write();
    });
}
namespace { std::atomic<uint64_t> loadCount{0}; }
uint64_t loads() { return loadCount.load(std::memory_order_acquire); }
void noteLoaded() { loadCount.fetch_add(1, std::memory_order_acq_rel); }
void complete(const std::string &value)
{ std::lock_guard<std::mutex> lock(mutex); message = value; working = false; std::fprintf(stderr,"[state] %s\n",value.c_str()); }
std::array<Slot, SlotCount> slots()
{
    std::array<Slot, SlotCount> out{};
    for (int i = 0; i < SlotCount; ++i)
    {
        const auto path = directory() / (i == 0 ? "quick.sotcstate" : "slot-" + std::to_string(i) + ".sotcstate");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) continue;
        out[i].bytes = std::filesystem::file_size(path, ec);
        if (ec) continue;
        const auto ft = std::filesystem::last_write_time(path, ec);
        if (ec) continue;
        out[i].exists = true;
        const auto st = std::chrono::time_point_cast<std::chrono::system_clock::duration>(ft - decltype(ft)::clock::now() + std::chrono::system_clock::now());
        const std::time_t time = std::chrono::system_clock::to_time_t(st);
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &time);
#else
        localtime_r(&time, &local);
#endif
        char text[32]{}; std::strftime(text, sizeof(text), "%d/%m %H:%M:%S", &local);
        out[i].modified = text;
    }
    return out;
}
uint32_t checksum(std::span<const uint8_t> bytes)
{
    // Slicing by eight preserves the existing reflected IEEE CRC-32 while
    // removing the serial dependency through every byte of a large state.
    static constexpr auto table = [] {
        std::array<std::array<uint32_t, 256>, 8> values{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
            values[0][i] = c;
        }
        for (size_t row = 1; row < values.size(); ++row)
            for (size_t i = 0; i < values[row].size(); ++i) {
                const auto previous = values[row - 1][i];
                values[row][i] = values[0][previous & 255u] ^ (previous >> 8);
            }
        return values;
    }();
    uint32_t c = ~0u;
    while (bytes.size() >= 8) {
        const auto first = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
            (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
        c ^= first;
        c = table[7][c & 255u] ^ table[6][(c >> 8) & 255u] ^ table[5][(c >> 16) & 255u] ^
            table[4][c >> 24] ^ table[3][bytes[4]] ^ table[2][bytes[5]] ^ table[1][bytes[6]] ^ table[0][bytes[7]];
        bytes = bytes.subspan(8);
    }
    for (const auto byte : bytes)
        c = table[0][(c ^ byte) & 255u] ^ (c >> 8);
    return ~c;
}

uint32_t checksum(const std::vector<uint8_t> &bytes) {
    return checksum(std::span<const uint8_t>(bytes));
}
}
