#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#if defined(__ANDROID__)
#include "runtime/ps2_android_runtime.h"
#include "runtime/host_menu.h"
#else
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_widescreen.h"
#endif

#include <bit>
#include <cmath>
#include <cstring>

namespace sotc_widescreen
{
namespace
{
    constexpr uint32_t kSetScreenWide = 0x01164468u; // set_screen_wide_and_progressive
    constexpr uint32_t kWideRatio = 0x0118FE64u;
    constexpr uint32_t kGetOption = 0x0134EF80u; // _optionWorkChk
    constexpr uint32_t kWideOptionIndex = 2;
    constexpr uint32_t kProgressiveOption = 0x011DF760u; // option 6
    constexpr uint32_t kGlVertex2f = 0x0108EA20u;
    constexpr uint32_t kGsReg = 0x001C5B00u;
    constexpr uint32_t kTexTransRequest = 0x010AAD48u;
    constexpr uint32_t kFtoi4 = 0x001BE700u; // iosFTOI4Vector
    constexpr uint32_t kReleaseFrame = 0x001C8078u;
    bool projectionReady = false;
    bool widescreenBackdropTexture = false;
    bool texturedSprite = false;
    // The first vertex after a sprite's PRIM write decides whether the
    // sprite starts right of the 4:3 frame.
    bool spriteFirstVertex = false;
    bool spriteBeyondFrame = false;

    template <uint32_t Address>
    PS2Runtime::RecompiledFunction original = nullptr;

    float requestedAspect()
    {
#if defined(__ANDROID__)
        return ps2x::android::requestedWidescreenAspect();
#else
        if (hostmenu::settings().screenMode.load(std::memory_order_relaxed) == hostmenu::kScreenWidescreen)
            return desktop_video::widescreenTargetAspect.load(std::memory_order_relaxed);
        return 0.0f;
#endif
    }

    float appliedAspect()
    {
#if defined(__ANDROID__)
        return ps2x::android::activeWidescreenAspect();
#else
        if (hostmenu::settings().widescreenActive.load(std::memory_order_relaxed))
            return desktop_video::widescreenAppliedAspect.load(std::memory_order_relaxed);
        return 0.0f;
#endif
    }

    void publishAspect(float aspect)
    {
#if defined(__ANDROID__)
        ps2x::android::setActiveWidescreenAspect(aspect);
#else
        const bool wide = aspect > 0.0f;
        desktop_video::widescreenAppliedAspect.store(wide ? aspect : hostmenu::kOriginalAspect, std::memory_order_relaxed);
        hostmenu::settings().widescreenActive.store(wide, std::memory_order_relaxed);
#endif
    }

    bool guestProgressiveMode(const uint8_t *rdram)
    {
        uint32_t progressive;
        std::memcpy(&progressive, rdram + kProgressiveOption, sizeof(progressive));
        return progressive != 0;
    }

    float projectionRatio(float aspect, bool progressive)
    {
        const float baseRatio = progressive ? 0.75f : 1.0f;
        constexpr float wideInterlaced = std::bit_cast<float>(0x3FAAAAAAu);
        const float pictureAspect = aspect > 0.0f ? aspect : hostmenu::kOriginalAspect;
        return pictureAspect == hostmenu::kWidescreenAspect ? (progressive ? 1.0f : wideInterlaced)
            : baseRatio * (pictureAspect / hostmenu::kOriginalAspect);
    }

    void applyProjection(uint8_t *rdram, float aspect, bool progressive)
    {
        const float ratio = projectionRatio(aspect, progressive);
        std::memcpy(rdram + kWideRatio, &ratio, sizeof(ratio));
        projectionReady = true;
        publishAspect(aspect);
    }

    void refreshProjection(uint8_t *rdram, float aspect)
    {
        // Refresh before building camera matrices so a save state never
        // overrides the host's current aspect selection.
        applyProjection(rdram, aspect, guestProgressiveMode(rdram));
    }

    template <uint32_t Address>
    void cameraHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == Address)
            refreshProjection(rdram, requestedAspect());
        original<Address>(rdram, ctx, runtime);
    }

    void setScreenWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const float aspect = requestedAspect();
        const bool progressive = GPR_U32(ctx, 5) != 0;
        SET_GPR_U32(ctx, 4, aspect > 0.0f ? 1u : 0u);
        original<kSetScreenWide>(rdram, ctx, runtime);
        applyProjection(rdram, aspect, progressive);
    }

    void releaseFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Static menus can draw again without rebuilding a camera.
        if (projectionReady)
        {
            const float aspect = requestedAspect();
#if defined(__ANDROID__)
            // A quick load can restore the game's ratio and progressive option
            // while the host's aspect selection stays the same.
            const bool progressive = guestProgressiveMode(rdram);
            float guestRatio;
            std::memcpy(&guestRatio, rdram + kWideRatio, sizeof(guestRatio));
            if (aspect != appliedAspect() || guestRatio != projectionRatio(aspect, progressive))
                applyProjection(rdram, aspect, progressive);
#else
            if (aspect != appliedAspect())
                refreshProjection(rdram, aspect);
#endif
        }
        original<kReleaseFrame>(rdram, ctx, runtime);
    }

    void getOption(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool wideOption = GPR_U32(ctx, 4) == kWideOptionIndex;
        original<kGetOption>(rdram, ctx, runtime);
        if (wideOption)
            SET_GPR_U32(ctx, 2, requestedAspect() > 0.0f ? 1u : 0u);
    }

    int32_t uiX(int32_t x, float scale)
    {
        if (scale == 0.75f)
            return static_cast<int32_t>((static_cast<int64_t>(x) * 3 + (x < 0 ? -2 : 2)) / 4);
        return static_cast<int32_t>(std::lround(static_cast<double>(x) * scale));
    }

    bool isSpriteCoordinate(uint32_t caller)
    {
        return caller >= 0x010A24C0u && caller < 0x010A5270u;
    }

    bool isLoadingCoordinate(uint32_t caller)
    {
        return caller >= 0x001C2DD0u && caller < 0x001C30D0u;
    }

    bool isUiCoordinate(uint32_t caller)
    {
        // Full-frame fades, cinema bars, screen copies, and the title
        // backdrop keep their original screen-wide coordinates.
        return (isSpriteCoordinate(caller) && !(texturedSprite && widescreenBackdropTexture)) || // menu and map sprites
               (caller >= 0x0134B490u && caller < 0x0134B6F8u) || // subtitles
               (caller >= 0x013F6B20u && caller < 0x013F8AA0u) || // HUD gauges
               (caller >= 0x0114FD00u && caller < 0x011500F8u) || // spriteDraw and variants
               (caller >= 0x01155B98u && caller < 0x01155ED8u);   // window sprites
    }

    bool isWidescreenBackdrop(const uint8_t *rdram, uint32_t resource)
    {
        // texSearchMopByName uses the NTO2 palette offset to find the name
        // after the CLUT. The options animation and the Game Over portrait
        // both cover the screen. The game selects a different portrait from
        // the boss definition or uses game_over_bg_default.
        const auto word = [&](uint32_t address) {
            uint32_t result;
            std::memcpy(&result, rdram + (address & PS2_RAM_MASK & ~3u), sizeof(result));
            return result;
        };
        if (!resource)
            return false;
        const uint32_t header = word(resource + 0x20u);
        if (!header || word(header) != 0x324F544Eu) // NTO2
            return false;
        const uint32_t psm = word(header + 0x1Cu) & 0x3Fu;
        const uint32_t paletteBytes = (psm == 0x13u || psm == 0x1Bu) ? 0x400u :
                                      (psm == 0x14u || psm == 0x24u || psm == 0x2Cu) ? 0x40u : 0u;
        const uint32_t name = (header + word(header + 0x18u) + paletteBytes) & PS2_RAM_MASK;
        constexpr char settingsName[] = "menu_sandstorm";
        constexpr char gameOverPrefix[] = "game_over_bg_";
        return (name <= PS2_RAM_SIZE - sizeof(settingsName) &&
                std::memcmp(rdram + name, settingsName, sizeof(settingsName)) == 0) ||
               (name <= PS2_RAM_SIZE - sizeof(gameOverPrefix) &&
                std::memcmp(rdram + name, gameOverPrefix, sizeof(gameOverPrefix) - 1u) == 0);
    }

    void texTransRequest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kTexTransRequest)
            widescreenBackdropTexture = isSpriteCoordinate(GPR_U32(ctx, 31)) && appliedAspect() > 0.0f &&
                                        isWidescreenBackdrop(rdram, GPR_U32(ctx, 4));
        original<kTexTransRequest>(rdram, ctx, runtime);
    }

    void gsReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = GPR_U32(ctx, 4);
        const uint32_t caller = GPR_U32(ctx, 31);
        if (reg == 0u && isSpriteCoordinate(caller)) // GS PRIM, bit 4 is TME
        {
            texturedSprite = (GPR_U32(ctx, 5) & 0x10u) != 0u;
            spriteFirstVertex = true;
            spriteBeyondFrame = false;
        }
        const bool loading = isLoadingCoordinate(caller);
        if ((reg != 0x4u && reg != 0x5u && reg != 0xCu && reg != 0xDu) || !(loading || isUiCoordinate(caller)))
            return original<kGsReg>(rdram, ctx, runtime);
        const float aspect = appliedAspect();
        if (aspect <= hostmenu::kOriginalAspect)
            return original<kGsReg>(rdram, ctx, runtime);

        const uint64_t value = GPR_U64(ctx, 5);
        constexpr int32_t center = 2048 * 16; // GS 12.4
        constexpr int32_t right = center + (512 / 2) * 16;
        // The indicator stays in the lower-right corner. Other UI uses the
        // center of the original 4:3 layout.
        const int32_t anchor = loading ? right : center;
        // Some menus park sprites past the right edge of the 4:3 frame, such
        // as a stray glyph on the memory card screen. Scaling them toward the
        // center would bring them into a wider picture, so they keep their place.
        if (isSpriteCoordinate(caller) && !loading)
        {
            if (spriteFirstVertex)
                spriteBeyondFrame = static_cast<int32_t>(value & 0xFFFFu) >= right;
            spriteFirstVertex = false;
            if (spriteBeyondFrame)
                return original<kGsReg>(rdram, ctx, runtime);
        }
        const auto x = static_cast<int32_t>(value & 0xFFFFu) - anchor;
        const float scale = hostmenu::kOriginalAspect / aspect;
        SET_GPR_U64(ctx, 5, (value & ~uint64_t{0xFFFFu}) | static_cast<uint64_t>(anchor + uiX(x, scale)));
        original<kGsReg>(rdram, ctx, runtime);
        SET_GPR_U64(ctx, 5, value);
    }

    void fontCoordinates(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t caller = GPR_U32(ctx, 31);
        const uint32_t output = GPR_U32(ctx, 4) & PS2_RAM_MASK & ~0xFu;
        original<kFtoi4>(rdram, ctx, runtime);
        if (caller < 0x0108FF60u || caller >= 0x010905A0u)
            return;
        const float aspect = appliedAspect();
        if (aspect <= hostmenu::kOriginalAspect)
            return;

        // Two relative X values in the font's packed (x0, y0, x1, y1).
        const float scale = hostmenu::kOriginalAspect / aspect;
        for (const uint32_t offset : {0u, 8u})
        {
            int32_t x;
            std::memcpy(&x, rdram + output + offset, sizeof(x));
            x = uiX(x, scale);
            std::memcpy(rdram + output + offset, &x, sizeof(x));
        }
    }

    void mapTrailVertex(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // SCUS pause-map trail vertices use centered screen coordinates. Apply
        // the same horizontal scale as the map and cursor's GS sprites before
        // glVertex2f packs the points for both the native and guest renderers.
        const uint32_t caller = GPR_U32(ctx, 31);
        if (ctx->pc != kGlVertex2f ||
            (caller != 0x01407850u && caller != 0x01407A30u &&
             caller != 0x01407C40u && caller != 0x01407C6Cu))
            return original<kGlVertex2f>(rdram, ctx, runtime);

        const float aspect = appliedAspect();
        if (aspect <= hostmenu::kOriginalAspect)
            return original<kGlVertex2f>(rdram, ctx, runtime);

        const float x = ctx->f[12];
        ctx->f[12] = x * (hostmenu::kOriginalAspect / aspect);
        original<kGlVertex2f>(rdram, ctx, runtime);
        ctx->f[12] = x;
    }

    template <uint32_t Address>
    void hook(PS2Runtime &runtime, PS2Runtime::RecompiledFunction replacement)
    {
        if (runtime.hasFunction(Address))
        {
            original<Address> = runtime.lookupFunction(Address);
            runtime.registerFunction(Address, replacement);
        }
    }
}

    void install(PS2Runtime &runtime)
    {
        projectionReady = false;
        widescreenBackdropTexture = false;
        texturedSprite = false;
        publishAspect(0.0f);
        if (!runtime.hasFunction(kSetScreenWide))
            return;
        hook<kReleaseFrame>(runtime, releaseFrame);
        hook<kSetScreenWide>(runtime, setScreenWide);
        hook<kGetOption>(runtime, getOption);
        // Entry points that build the render, scissor, and culling matrices,
        // or read the aspect to update dependent camera state.
        hook<0x01162E30u>(runtime, cameraHook<0x01162E30u>); // update_camera_obj
        hook<0x01164500u>(runtime, cameraHook<0x01164500u>); // get_aspect_ratio
        hook<0x011645B0u>(runtime, cameraHook<0x011645B0u>); // create_original_clip_matrix
        hook<0x01164710u>(runtime, cameraHook<0x01164710u>); // update_clip_screen
        hook<0x01164858u>(runtime, cameraHook<0x01164858u>); // distance to screen
        hook<0x01164AC0u>(runtime, cameraHook<0x01164AC0u>); // enlarged frustum
        // Wrap the native GS recorder when present so both paths use the
        // same corrected sprite positions.
        hook<kTexTransRequest>(runtime, texTransRequest);
        hook<kGsReg>(runtime, gsReg);
        hook<kFtoi4>(runtime, fontCoordinates);
        hook<kGlVertex2f>(runtime, mapTrailVertex);
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        hostmenu::enableWidescreen();
#endif
    }
}
