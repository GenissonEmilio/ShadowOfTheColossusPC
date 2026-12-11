#pragma once

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

namespace sotc_free_roam {

constexpr uint32_t kSetActiveBoss = 0x013494D8u;
constexpr uint32_t kInitialSelectionReturn = 0x01350F10u;
constexpr uint32_t kBossCount = 16;
constexpr uint32_t kRecordSize = 0xECu;
constexpr uint32_t kAttractMode = 0x01465E38u;

inline PS2Runtime::RecompiledFunction guestSetActiveBoss = nullptr;
inline uint32_t chosenBoss = 0;

inline void reportError(const char *detail)
{
    std::fprintf(stderr, "[free roam] error: %s\n", detail);
    std::fflush(stderr);
}

[[noreturn]] inline void failStartup(const char *detail)
{
    reportError(detail);
    throw std::runtime_error(detail);
}

inline uint32_t word(const uint8_t *ram, uint32_t address)
{
    uint32_t value;
    std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

inline bool inRam(uint32_t address, uint32_t size)
{
    return address >= 0x00100000u && (address & 3u) == 0 && address <= PS2_RAM_SIZE - size;
}

inline uint32_t bossRecords(const uint8_t *ram)
{
    // Decode the live, relocated boss status sheet address from
    // bossStatGetDeadBossNum. GAMECORE relocates both immediates.
    const uint32_t upper = word(ram, 0x0134A38Cu);
    const uint32_t lower = word(ram, 0x0134A398u);
    if ((upper >> 16) != 0x3C02u || (lower >> 16) != 0x2442u)
        return 0;
    const uint32_t sheet = (upper << 16) + static_cast<int16_t>(lower & 0xFFFFu);
    if (!inRam(sheet, 0x14u) || word(ram, sheet + 0x0Cu) != kBossCount)
        return 0;
    const uint32_t records = word(ram, sheet + 0x10u);
    return inRam(records, kBossCount * kRecordSize) ? records : 0;
}

struct InitialSelection
{
    uint32_t target = 0;
    const char *error = nullptr;
};

inline InitialSelection initialSelection(const uint8_t *ram, uint32_t caller, uint32_t record, uint32_t boss)
{
    if (caller != kInitialSelectionReturn)
        return {};
    if (!ram)
        return {0u, "guest RAM is unavailable at initial colossus selection"};
    if (word(ram, kAttractMode))
        return {};

    const uint32_t first = bossRecords(ram);
    if (!first)
        return {0u, "invalid relocated USA colossus table at initial selection"};
    // The original new-game flow is about to pass Valus, the first record.
    if (record != first)
        return {0u, "initial colossus argument does not match the first table record"};
    return {first + (boss - 1u) * kRecordSize};
}

inline void selectBoss(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const auto selection = initialSelection(ram, GPR_U32(ctx, 31), GPR_U32(ctx, 4), chosenBoss);
    if (selection.error)
    {
        reportError(selection.error);
        runtime->requestStop();
        return;
    }

    if (selection.target)
    {
        SET_GPR_U32(ctx, 4, selection.target);
        std::fprintf(stderr, "[free roam] initial colossus request passed to guest: %u\n", chosenBoss);
    }
    guestSetActiveBoss(ram, ctx, runtime);
}

inline void install(PS2Runtime &runtime, const char *selection)
{
    uint32_t boss = 0;
    const char *end = selection + std::strlen(selection);
    const auto result = std::from_chars(selection, end, boss);
    if (result.ec != std::errc{} || result.ptr != end || boss == 0 || boss > kBossCount)
        failStartup("SOTC_FREE_ROAM_BOSS must be an integer from 1 to 16");
    if (std::getenv("PS2X_MODULE_CAPTURE"))
        failStartup("invocation cannot run during module capture");
    const char *cards = std::getenv("PS2X_MEMCARD_DIR");
#if defined(_WIN32)
    const wchar_t *states = _wgetenv(L"PS2X_STATE_DIR");
#else
    const char *states = std::getenv("PS2X_STATE_DIR");
#endif
    if (!cards || !*cards)
        failStartup("PS2X_MEMCARD_DIR is required for an isolated session");
    if (!states || !*states)
        failStartup("PS2X_STATE_DIR is required for an isolated session");
    if (!runtime.hasFunction(kSetActiveBoss))
        failStartup("this USA executable is missing the colossus selection function");

    // The older directory-backed card API also needs a separate root.
    auto paths = PS2Runtime::getIoPaths();
    paths.mcRoot = std::filesystem::path(cards).parent_path() / "mc0";
    PS2Runtime::setIoPaths(paths);

    const auto original = runtime.lookupFunction(kSetActiveBoss);
    if (original != selectBoss)
    {
        if (!runtime.registerFunction(kSetActiveBoss, selectBoss))
            failStartup("could not install the USA colossus selection hook");
        guestSetActiveBoss = original;
    }
    chosenBoss = boss;
    std::fputs("[free roam] session ready\n", stderr);
    std::fflush(stderr);
}

} // namespace sotc_free_roam
