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
    };

    inline constexpr Edition usa{0x014195D8u, 0x002138B4u, 0x011DF760u, 0x0108FBD8u};
    inline constexpr Edition pal{0x0142ADB0u, 0x0020EAB4u, 0x011EB520u, 0x0108AEF8u};

    template <const Edition &edition>
    inline PS2Runtime::RecompiledFunction original = nullptr;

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
    void install(PS2Runtime &runtime)
    {
        const char *preference = std::getenv("SOTC_PROGRESSIVE_SCAN");
        const std::string_view requested = preference ? preference : "";
        if ((requested != "0" && requested != "1") ||
            !runtime.hasFunction(edition.setAspect) || !runtime.hasFunction(edition.requestFramebuffer))
            return;
        const auto function = runtime.lookupFunction(edition.setAspect);
        if (function == setAspect<edition>)
            return;
        pendingMode<edition> = requested == "1" ? 1 : 0;
        original<edition> = function;
        runtime.registerFunction(edition.setAspect, setAspect<edition>);
    }
}
