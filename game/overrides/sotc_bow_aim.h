#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_camera.h"

namespace sotc_bow_aim
{
    struct Edition
    {
        uint32_t updateSight;
        uint32_t returnAddress;
        uint32_t bowConfiguration;
    };

    // doit_nico_sight_on, its return to the player update, and the
    // configuration supplied by both bow sight initializers.
    inline constexpr Edition usa{0x013A9508u, 0x013B2E0Cu, 0x014658B0u};
    inline constexpr Edition pal{0x013B87C8u, 0x013C215Cu, 0x01477310u};

    template <const Edition &edition>
    inline PS2Runtime::RecompiledFunction original = nullptr;

    template <const Edition &edition>
    void updateSight(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The sight retains its initialization configuration at +8.
        // The sword uses a different configuration at this same call site.
        const uint32_t sight = GPR_U32(ctx, 4);
        if (GPR_U32(ctx, 31) == edition.returnAddress &&
            sight != 0 && sight <= PS2_RAM_SIZE - 12 && sight % 4 == 0 &&
            Ps2FastRead32(rdram, sight) != 0 &&
            Ps2FastRead32(rdram, sight + 8) == edition.bowConfiguration)
        {
            const auto motion = desktop_input::mouseMotion();
            if (motion.x != 0.0f || motion.y != 0.0f)
            {
                // These arguments already contain normalized left-stick input.
                // Feed mouse motion at the same point, past the stick dead zone.
                ctx->f[13] = motion.x;
                ctx->f[14] = motion.y;
            }
        }
        original<edition>(rdram, ctx, runtime);
    }

    template <const Edition &edition>
    void install(PS2Runtime &runtime)
    {
        if (!runtime.hasFunction(edition.updateSight))
            return;
        const auto update = runtime.lookupFunction(edition.updateSight);
        if (update == updateSight<edition>)
            return;
        original<edition> = update;
        runtime.registerFunction(edition.updateSight, updateSight<edition>);
    }
}
