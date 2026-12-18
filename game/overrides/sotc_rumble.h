#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/ps2_pad_rumble.h"

namespace sotc_rumble
{
    struct Region
    {
        uint32_t sendActuators;
        uint32_t padTickReturn;
    };
    inline constexpr Region usa{0x00104EF8u, 0x001B1FF8u};
    inline constexpr Region pal{0x001047F0u, 0x001ACD90u};

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    template <const Region &region>
    inline PS2Runtime::RecompiledFunction original = nullptr;

    template <const Region &region>
    void sendActuators(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // iosPadTickProc sends each pad's two actuator bytes through libvib.
        // Its loop index in s3 distinguishes the emulated player-one pad.
        if (ctx->pc == region.sendActuators && GPR_U32(ctx, 31) == region.padTickReturn &&
            GPR_U32(ctx, 19) == 0)
        {
            const uint32_t address = GPR_U32(ctx, 5);
            const auto *small = getMemPtr(rdram, address);
            const auto *large = getMemPtr(rdram, address + 1u);
            if (small && large)
                ps2pad::setRumble((*small & 1u) != 0, *large);
        }
        original<region>(rdram, ctx, runtime);
    }

    template <const Region &region>
    void install(PS2Runtime &runtime)
    {
        if (!runtime.hasFunction(region.sendActuators))
            return;
        const auto function = runtime.lookupFunction(region.sendActuators);
        if (function == sendActuators<region>)
            return;
        original<region> = function;
        runtime.registerFunction(region.sendActuators, sendActuators<region>);
    }
#else
    template <const Region &>
    void install(PS2Runtime &) {}
#endif
}
