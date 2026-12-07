#include "../../game/overrides/sotc_achievements.h"

#include <cassert>
#include <utility>
#include <vector>

namespace
{
    using namespace sotc_achievements;
    constexpr uint32_t sheet = 0x0156B400u;
    constexpr uint32_t first = 0x0156A540u;
    constexpr uint32_t entrySize = 0xECu;
    constexpr std::array<uint32_t, 16> aliveFlags{
        0x2D, 0x2C, 0x28, 0x30, 0x29, 0x2E, 0x36, 0x35,
        0x2A, 0x33, 0x31, 0x32, 0x2B, 0x34, 0x2F, 0x37};
    std::vector<uint8_t> ram(PS2_RAM_SIZE);
    std::vector<std::pair<std::string_view, bool>> events;
    unsigned guestCalls = 0;
    bool guestWrites = true;

    void put(uint32_t address, uint32_t value)
    {
        std::memcpy(ram.data() + address, &value, sizeof(value));
    }

    template <const GuestLayout &layout>
    void clearBossFlag(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ++guestCalls;
        const uint32_t entry = GPR_U32(ctx, 4);
        if (entry >= first && entry < first + entrySize * aliveFlags.size() && guestWrites)
        {
            const uint32_t flag = readWord(ram.data(), entry + 0x18u);
            ram[layout.gameFlags + flag / 8u] &= ~(1u << (flag % 8u));
        }
        ctx->pc = GPR_U32(ctx, 31);
    }

    template <const GuestLayout &layout>
    void writeClearCount(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ++guestCalls;
        if (guestWrites)
            put(layout.gameClearCount, GPR_U32(ctx, 4));
        ctx->pc = GPR_U32(ctx, 31);
    }

    template <const GuestLayout &layout>
    void defeatCall(uint32_t caller, uint32_t entry)
    {
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 31, caller);
        SET_GPR_U32(&ctx, 4, entry);
        const unsigned expectedCalls = guestCalls + 1u;
        setDeadBoss<layout>(ram.data(), &ctx, nullptr);
        assert(guestCalls == expectedCalls);
        assert(ctx.pc == caller);
    }

    template <const GuestLayout &layout>
    void endingCall(uint32_t caller, uint32_t count, uint32_t previous)
    {
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 31, caller);
        SET_GPR_U32(&ctx, 4, count);
        SET_GPR_U32(&ctx, 18, previous);
        const unsigned expectedCalls = guestCalls + 1u;
        setGameClearCount<layout>(ram.data(), &ctx, nullptr);
        assert(guestCalls == expectedCalls);
        assert(ctx.pc == caller);
    }

    void enableAssists(bool enabled)
    {
#if defined(_WIN32)
        assert(_putenv_s("SOTC_INFINITE_GRIP", enabled ? "1" : "") == 0);
#else
        assert(setenv("SOTC_INFINITE_GRIP", enabled ? "1" : "0", 1) == 0);
#endif
    }

    template <const GuestLayout &layout>
    void checkEdition()
    {
        guestSetDeadBoss<layout> = clearBossFlag<layout>;
        guestSetGameClearCount<layout> = writeClearCount<layout>;
        put(layout.bossSheetHi, 0x3C040157u);
        put(layout.bossSheetLo, 0x2484B400u);
        put(sheet + 0xCu, aliveFlags.size());
        put(sheet + 0x10u, first);
        for (unsigned index = 0; index < aliveFlags.size(); ++index)
            put(first + index * entrySize + 0x18u, aliveFlags[index]);

        put(layout.gameFlags + 4u, 0x00FFFF00u);
        defeatCall<layout>(layout.bossDeathReturn - 4u, first);
        defeatCall<layout>(layout.bossDeathReturn, first); // flag already cleared
        defeatCall<layout>(layout.bossDeathReturn, 0xFFFFFFFCu);
        assert(events.empty());

        for (const uint32_t mode : {layout.attractMode, layout.timeAttackMode, layout.reminiscenceMode})
        {
            put(layout.gameFlags + 4u, 0x00FFFF00u);
            put(mode, 1u);
            defeatCall<layout>(layout.bossDeathReturn, first);
            endingCall<layout>(layout.endingReturn, 1u, 0u);
            put(mode, 0u);
        }
        assert(events.empty());

        put(layout.gameFlags + 4u, 0x00FFFF00u);
        guestWrites = false;
        defeatCall<layout>(layout.bossDeathReturn, first);
        // Incomplete ending setter plus a count different from the guest input.
        endingCall<layout>(layout.endingReturn, 2u, 1u);
        endingCall<layout>(layout.endingReturn, 1u, 0u); // preexisting count
        assert(events.empty());

        guestWrites = true;
        for (unsigned index = 0; index < aliveFlags.size(); ++index)
            defeatCall<layout>(layout.bossDeathReturn, first + index * entrySize);
        assert(events.size() == colossusIds.size());
        for (unsigned index = 0; index < colossusIds.size(); ++index)
            assert((events[index] == std::pair{colossusIds[index], &layout == &usa}));

        endingCall<layout>(layout.endingReturn - 4u, 1u, 0u);
        endingCall<layout>(layout.endingReturn, 3u, 1u);
        assert(events.size() == colossusIds.size());
        endingCall<layout>(layout.endingReturn, 4u, 3u);
        assert(events.size() == colossusIds.size() + 1u);
        assert((events.back() == std::pair{std::string_view("campaign_complete"), &layout == &usa}));
        events.clear();
    }
}

void ps2x::achievements::unlock(std::string_view id, bool casual)
{
    events.emplace_back(id, casual);
}

int main()
{
    enableAssists(true);
    checkEdition<usa>();
    checkEdition<pal>();
    enableAssists(false);
}
