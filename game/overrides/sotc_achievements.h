#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/achievements.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace sotc_achievements
{
    struct GuestLayout
    {
        uint32_t setDeadBoss;
        uint32_t bossDeathReturn;
        uint32_t bossSheetHi;
        uint32_t bossSheetLo;
        uint32_t gameFlags;
        uint32_t attractMode;
        uint32_t timeAttackMode;
        uint32_t reminiscenceMode;
        uint32_t setGameClearCount;
        uint32_t endingReturn;
        uint32_t gameClearCount;
    };

    // SCUS-97472 and SCES-53326 v1.00 GAMECORE symbols and call sites.
    // In each edition, the st_boss_dead call runs after the defeat sequence. The other
    // call to bossStatSetDeadBoss, from st_gameflow, is stage bookkeeping.
    inline constexpr GuestLayout usa{
        .setDeadBoss = 0x0134A338u,
        .bossDeathReturn = 0x013D0A04u,
        .bossSheetHi = 0x0134A4D4u,
        .bossSheetLo = 0x0134A4DCu,
        .gameFlags = 0x011DF7D0u,
        .attractMode = 0x01465E38u,
        .timeAttackMode = 0x01465D38u,
        .reminiscenceMode = 0x01465D3Cu,
        .setGameClearCount = 0x0134F298u,
        .endingReturn = 0x01351DC8u,
        .gameClearCount = 0x011E0074u,
    };
    inline constexpr GuestLayout pal{
        .setDeadBoss = 0x0135B150u,
        .bossDeathReturn = 0x013E0264u,
        .bossSheetHi = 0x0135B2ECu,
        .bossSheetLo = 0x0135B2F4u,
        .gameFlags = 0x011EB590u,
        .attractMode = 0x014778A0u,
        .timeAttackMode = 0x014777A0u,
        .reminiscenceMode = 0x014777A4u,
        .setGameClearCount = 0x01360130u,
        .endingReturn = 0x01362E80u,
        .gameClearCount = 0x011EBE34u,
    };

    inline constexpr std::array<std::string_view, 16> colossusIds{
        "colossus_01", "colossus_02", "colossus_03", "colossus_04",
        "colossus_05", "colossus_06", "colossus_07", "colossus_08",
        "colossus_09", "colossus_10", "colossus_11", "colossus_12",
        "colossus_13", "colossus_14", "colossus_15", "colossus_16"};

    inline uint32_t readWord(const uint8_t *ram, uint32_t address)
    {
        uint32_t value;
        std::memcpy(&value, ram + address, sizeof(value));
        return value;
    }

    inline bool validRamRange(uint32_t address, uint32_t size)
    {
        return address >= 0x00100000u && (address & 3u) == 0 && address <= PS2_RAM_SIZE - size;
    }

    inline bool campaignMode(const GuestLayout &layout, const uint8_t *ram)
    {
        return ram && !readWord(ram, layout.attractMode) && !readWord(ram, layout.timeAttackMode) &&
            !readWord(ram, layout.reminiscenceMode);
    }

    struct Defeat
    {
        std::string_view id;
        uint32_t flagAddress = 0;
        uint8_t flagMask = 0;
    };

    inline Defeat findDefeat(const GuestLayout &layout, const uint8_t *ram, uint32_t caller, uint32_t entry)
    {
        if (caller != layout.bossDeathReturn || !campaignMode(layout, ram))
            return {};

        // bossStatGetActiveBoss addresses the live sheet via a loader-relocated
        // LUI/ADDIU pair, then indexes its ordered records with a 0xec stride.
        const uint32_t hi = readWord(ram, layout.bossSheetHi);
        const uint32_t lo = readWord(ram, layout.bossSheetLo);
        if ((hi >> 16) != 0x3C04u || (lo >> 16) != 0x2484u)
            return {};
        const uint32_t sheet = (hi & 0xFFFFu) * 0x10000u + static_cast<int16_t>(lo & 0xFFFFu);
        if (!validRamRange(sheet, 0x14u) || readWord(ram, sheet + 0xCu) != colossusIds.size())
            return {};

        constexpr uint32_t entrySize = 0xECu;
        const uint32_t first = readWord(ram, sheet + 0x10u);
        constexpr uint32_t tableSize = entrySize * colossusIds.size();
        if (!validRamRange(first, tableSize) || entry < first || entry - first >= tableSize ||
            (entry - first) % entrySize != 0)
            return {};

        // bossStatSetDeadBoss clears the alive bit indexed by entry[0x18].
        const uint32_t flag = readWord(ram, entry + 0x18u);
        if (flag < 0x28u || flag > 0x37u)
            return {};
        const uint32_t flagAddress = layout.gameFlags + flag / 8u;
        const auto mask = static_cast<uint8_t>(1u << (flag % 8u));
        if ((ram[flagAddress] & mask) == 0)
            return {};
        return {colossusIds[(entry - first) / entrySize], flagAddress, mask};
    }

    inline bool assistEnabled(const char *name)
    {
        const char *value = std::getenv(name);
        return value && std::strcmp(value, "1") == 0;
    }

    template <const GuestLayout &layout>
    inline bool assisted()
    {
        // The two runtime cheats are implemented only in the USA edition.
        return &layout == &usa && (assistEnabled("SOTC_INFINITE_HEALTH") || assistEnabled("SOTC_INFINITE_GRIP"));
    }

    template <const GuestLayout &layout>
    inline PS2Runtime::RecompiledFunction guestSetDeadBoss = nullptr;
    template <const GuestLayout &layout>
    inline PS2Runtime::RecompiledFunction guestSetGameClearCount = nullptr;

    template <const GuestLayout &layout>
    void setDeadBoss(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const auto defeat = findDefeat(layout, ram, GPR_U32(ctx, 31), GPR_U32(ctx, 4));
        guestSetDeadBoss<layout>(ram, ctx, runtime);
        if (!defeat.id.empty() && ctx->pc == layout.bossDeathReturn && (ram[defeat.flagAddress] & defeat.flagMask) == 0)
            ps2x::achievements::unlock(defeat.id, assisted<layout>());
    }

    template <const GuestLayout &layout>
    void setGameClearCount(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t count = GPR_U32(ctx, 4);
        // st_gameflow completes st_endingflow and calls StartEndTelop before
        // passing the previous clear count (saved in $s2) plus one to the setter.
        const bool reachedEnding = GPR_U32(ctx, 31) == layout.endingReturn && campaignMode(layout, ram) &&
            count != 0 && count == GPR_U32(ctx, 18) + 1u && readWord(ram, layout.gameClearCount) != count;
        guestSetGameClearCount<layout>(ram, ctx, runtime);
        if (reachedEnding && ctx->pc == layout.endingReturn && readWord(ram, layout.gameClearCount) == count)
            ps2x::achievements::unlock("campaign_complete", assisted<layout>());
    }

    template <const GuestLayout &layout>
    void install(PS2Runtime &runtime)
    {
        if (std::getenv("PS2X_MODULE_CAPTURE") || std::getenv("PS2X_INPUT_SCRIPT") || std::getenv("SOTC_DIFFTEST"))
            return;
        if (runtime.hasFunction(layout.setDeadBoss))
        {
            const auto original = runtime.lookupFunction(layout.setDeadBoss);
            if (original != setDeadBoss<layout>)
            {
                guestSetDeadBoss<layout> = original;
                runtime.registerFunction(layout.setDeadBoss, setDeadBoss<layout>);
            }
        }
        if (runtime.hasFunction(layout.setGameClearCount))
        {
            const auto original = runtime.lookupFunction(layout.setGameClearCount);
            if (original != setGameClearCount<layout>)
            {
                guestSetGameClearCount<layout> = original;
                runtime.registerFunction(layout.setGameClearCount, setGameClearCount<layout>);
            }
        }
    }
}
