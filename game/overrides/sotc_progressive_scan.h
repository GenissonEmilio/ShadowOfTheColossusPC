#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace sotc_progressive_scan
{
    struct Edition
    {
        uint32_t setAspect;
        uint32_t progressiveMode;
        uint32_t progressiveOption;
        uint32_t requestFramebuffer;
        uint32_t bootCheck;
        uint32_t bootCheckReturn;
    };

    inline constexpr Edition usa{0x014195D8u, 0x002138B4u, 0x011DF760u, 0x0108FBD8u,
                                 0x013CF228u, 0x01352A58u};
    inline constexpr Edition pal{0x0142ADB0u, 0x0020EAB4u, 0x011EB520u, 0x0108AEF8u,
                                 0x013DE9F0u, 0x01363BA8u};

    template <const Edition &edition>
    inline PS2Runtime::RecompiledFunction original = nullptr;

    template <const Edition &edition>
    inline PS2Runtime::RecompiledFunction originalBootCheck = nullptr;

    template <const Edition &edition>
    inline int pendingMode = -1;

    template <const Edition &edition>
    void setAspect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto &pending = pendingMode<edition>;
        if (ctx->pc == edition.setAspect && pending >= 0)
        {
            const auto enabled = static_cast<uint32_t>(pending);
            pending = -1;
            // The guest's progressive-scan menu sets both flags before asking
            // the display loop to reinitialize the framebuffer.
            std::memcpy(rdram + edition.progressiveMode, &enabled, sizeof(enabled));
            std::memcpy(rdram + edition.progressiveOption, &enabled, sizeof(enabled));
            auto video = *ctx;
            video.pc = edition.requestFramebuffer;
            // PAL takes the function to call after rebuilding the framebuffer.
            SET_GPR_U32(&video, 4, edition.setAspect);
            runtime->lookupFunction(edition.requestFramebuffer)(rdram, &video, runtime);
            std::fprintf(stderr, "[sotc:scan] launcher startup mode=%s\n",
                         enabled ? "progressive" : "interlaced");
        }
        original<edition>(rdram, ctx, runtime);
    }

    template <const Edition &edition>
    void finishBootCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t result = GPR_U32(ctx, 4);
        if (ctx->pc != edition.bootCheck || GPR_U32(ctx, 31) != edition.bootCheckReturn ||
            result == 0 || result > PS2_RAM_SIZE - sizeof(uint32_t))
            return originalBootCheck<edition>(rdram, ctx, runtime);
        // This startup caller only waits for the warning screen's completion
        // flag. An explicit launcher choice already confirms the startup mode.
        Ps2FastWrite32(rdram, result, 1);
        ctx->pc = edition.bootCheckReturn;
    }

    template <const Edition &edition>
    void install(PS2Runtime &runtime)
    {
        const char *preference = std::getenv("SOTC_PROGRESSIVE_SCAN");
        const std::string_view requested = preference ? preference : "";
        if ((requested != "0" && requested != "1") ||
            !runtime.hasFunction(edition.setAspect) || !runtime.hasFunction(edition.requestFramebuffer) ||
            !runtime.hasFunction(edition.bootCheck))
            return;
        const auto function = runtime.lookupFunction(edition.setAspect);
        if (function == setAspect<edition>)
            return;
        pendingMode<edition> = requested == "1" ? 1 : 0;
        original<edition> = function;
        originalBootCheck<edition> = runtime.lookupFunction(edition.bootCheck);
        runtime.registerFunction(edition.setAspect, setAspect<edition>);
        runtime.registerFunction(edition.bootCheck, finishBootCheck<edition>);
    }
}
