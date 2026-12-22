#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

namespace sotc_widescreen
{
namespace
{
    constexpr uint32_t kGlVertex2f = 0x0108EA20u;

    template <uint32_t Address>
    PS2Runtime::RecompiledFunction original = nullptr;

    void mapTrailVertex(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
}
}

#if defined(__ANDROID__)

#include "runtime/ps2_android_runtime.h"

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
    constexpr uint32_t kProgressiveOption = 0x011DF760u;
    constexpr uint32_t kGsReg = 0x001C5B00u;
    constexpr uint32_t kFtoi4 = 0x001BE700u; // iosFTOI4Vector
    constexpr uint32_t kReleaseFrame = 0x001C8078u;
    bool projectionReady = false;

    void refreshProjection(uint8_t *rdram, float aspect)
    {
        uint32_t progressive = 0;
        std::memcpy(&progressive, rdram + kProgressiveOption, sizeof(progressive));
        // Keep the game's vertical projection and expand its horizontal frustum.
        // The guest's progressive mode uses a different base ratio.
        const float baseRatio = progressive ? 0.75f : 1.0f;
        const float ratio = aspect > 0.0f ? baseRatio * (aspect / ps2x::android::kOriginalAspect) : baseRatio;
        std::memcpy(rdram + kWideRatio, &ratio, sizeof(ratio));
        projectionReady = true;
        ps2x::android::setActiveWidescreenAspect(aspect);
    }

    template <uint32_t Address>
    void cameraHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == Address)
            refreshProjection(rdram, ps2x::android::requestedWidescreenAspect());
        original<Address>(rdram, ctx, runtime);
    }

    void releaseFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The title and static menus can draw frames without rebuilding a camera.
        const float aspect = ps2x::android::requestedWidescreenAspect();
        if (projectionReady && aspect != ps2x::android::activeWidescreenAspect())
            refreshProjection(rdram, aspect);
        original<kReleaseFrame>(rdram, ctx, runtime);
    }

    void setScreenWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const float aspect = ps2x::android::requestedWidescreenAspect();
        SET_GPR_U32(ctx, 4, aspect > 0.0f ? 1u : 0u);
        original<kSetScreenWide>(rdram, ctx, runtime);
        refreshProjection(rdram, aspect);
    }

    void getOption(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool wideOption = GPR_U32(ctx, 4) == kWideOptionIndex;
        original<kGetOption>(rdram, ctx, runtime);
        if (wideOption)
            SET_GPR_U32(ctx, 2, ps2x::android::requestedWidescreenAspect() > 0.0f ? 1u : 0u);
    }

    int32_t uiX(int32_t x, float aspect)
    {
        // Keep the original 4:3 layout centered in the expanded picture.
        const double scale = static_cast<double>(ps2x::android::kOriginalAspect) / aspect;
        return static_cast<int32_t>(std::lround(x * scale));
    }

    bool isUiCoordinate(uint32_t caller)
    {
        // Full-frame fades, cinema bars and screen copies fill the expanded picture.
        return (caller >= 0x010A24C0u && caller < 0x010A5270u) || // menu and map sprites
               (caller >= 0x0134B490u && caller < 0x0134B6F8u) || // subtitles
               (caller >= 0x013F6B20u && caller < 0x013F8AA0u) || // HUD gauges
               (caller >= 0x0114FD00u && caller < 0x011500F8u) || // spriteDraw and variants
               (caller >= 0x01155B98u && caller < 0x01155ED8u);   // window sprites
    }

    void gsReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = GPR_U32(ctx, 4);
        const float aspect = ps2x::android::activeWidescreenAspect();
        if (aspect <= 0.0f || (reg != 0x4u && reg != 0x5u && reg != 0xCu && reg != 0xDu) || !isUiCoordinate(GPR_U32(ctx, 31)))
            return original<kGsReg>(rdram, ctx, runtime);

        const uint64_t value = GPR_U64(ctx, 5);
        constexpr int32_t center = 2048 * 16; // GS 12.4
        const auto x = static_cast<int32_t>(value & 0xFFFFu) - center;
        SET_GPR_U64(ctx, 5, (value & ~uint64_t{0xFFFFu}) | static_cast<uint64_t>(center + uiX(x, aspect)));
        original<kGsReg>(rdram, ctx, runtime);
        SET_GPR_U64(ctx, 5, value);
    }

    void fontCoordinates(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t caller = GPR_U32(ctx, 31);
        const uint32_t output = GPR_U32(ctx, 4) & PS2_RAM_MASK & ~0xFu;
        original<kFtoi4>(rdram, ctx, runtime);
        const float aspect = ps2x::android::activeWidescreenAspect();
        if (aspect <= 0.0f || caller < 0x0108FF60u || caller >= 0x010905A0u)
            return;

        // The font packs its two relative X coordinates as (x0, y0, x1, y1).
        for (const uint32_t offset : {0u, 8u})
        {
            int32_t x;
            std::memcpy(&x, rdram + output + offset, sizeof(x));
            x = uiX(x, aspect);
            std::memcpy(rdram + output + offset, &x, sizeof(x));
        }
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
        ps2x::android::setActiveWidescreenAspect(0.0f);
        if (!runtime.hasFunction(kSetScreenWide))
            return;
        hook<kReleaseFrame>(runtime, releaseFrame);
        hook<kSetScreenWide>(runtime, setScreenWide);
        hook<kGetOption>(runtime, getOption);
        // The game builds separate draw, clip and culling matrices.
        hook<0x01162E30u>(runtime, cameraHook<0x01162E30u>); // update_camera_obj
        hook<0x01164500u>(runtime, cameraHook<0x01164500u>); // get_aspect_ratio
        hook<0x011645B0u>(runtime, cameraHook<0x011645B0u>); // create_original_clip_matrix
        hook<0x01164710u>(runtime, cameraHook<0x01164710u>); // update_clip_screen
        hook<0x01164858u>(runtime, cameraHook<0x01164858u>); // distance to screen
        hook<0x01164AC0u>(runtime, cameraHook<0x01164AC0u>); // enlarged frustum
        // Installed after the native renderer so both renderers see the corrected GS coordinates.
        hook<kGsReg>(runtime, gsReg);
        hook<kFtoi4>(runtime, fontCoordinates);
        hook<kGlVertex2f>(runtime, mapTrailVertex);
    }
}

#else

#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_widescreen.h"

#include <algorithm>
#include <bit>
#include <climits>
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

    // The grip gauge grows with every colossus. Late in the game it covers
    // the weapon icon's left edge and the life bar's top, which shows more
    // on a wide picture. Its bounds from the last frame fit it into the
    // space left of the icon and above the bar, in GS 12.4 units of the
    // 4:3 layout.
    struct GripBounds
    {
        int32_t left = INT32_MAX, top = INT32_MAX, right = INT32_MIN, bottom = INT32_MIN;
        bool empty() const { return right < left; }
    };
    GripBounds gripDrawn;
    GripBounds gripLast;
    constexpr int32_t kGripRight = 35696;    // 3 pixels left of the weapon icon's frame
    constexpr int32_t kGripBottom = 35680;   // 3 pixels above the life bar
    constexpr int32_t kGripHeight = 54 * 16; // a little taller than the weapon icon

    bool selected()
    {
        return hostmenu::settings().screenMode.load(std::memory_order_relaxed) == hostmenu::kScreenWidescreen;
    }

    bool active()
    {
        return hostmenu::settings().widescreenActive.load(std::memory_order_relaxed);
    }

    float targetAspect(bool wide)
    {
        return wide ? desktop_video::widescreenTargetAspect.load(std::memory_order_relaxed)
                    : hostmenu::kOriginalAspect;
    }

    void applyProjection(uint8_t *rdram, bool wide, bool progressive)
    {
        auto &settings = hostmenu::settings();
        const float aspect = targetAspect(wide);
        const float baseRatio = progressive ? 0.75f : 1.0f;
        constexpr float wideInterlaced = std::bit_cast<float>(0x3FAAAAAAu);
        const float ratio = aspect == hostmenu::kWidescreenAspect ? (progressive ? 1.0f : wideInterlaced)
                                                                  : baseRatio * (aspect / hostmenu::kOriginalAspect);
        std::memcpy(rdram + kWideRatio, &ratio, sizeof(ratio));
        projectionReady = true;
        desktop_video::widescreenAppliedAspect.store(aspect, std::memory_order_relaxed);
        settings.widescreenActive.store(wide, std::memory_order_relaxed);
    }

    void refreshProjection(uint8_t *rdram)
    {
        uint32_t progressive = 0;
        std::memcpy(&progressive, rdram + kProgressiveOption, sizeof(progressive));
        // Refresh before building camera matrices so a save state never
        // overrides the host's current aspect selection.
        applyProjection(rdram, selected(), progressive != 0);
    }

    template <uint32_t Address>
    void cameraHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == Address)
            refreshProjection(rdram);
        original<Address>(rdram, ctx, runtime);
    }

    void setScreenWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool wide = selected();
        const bool progressive = GPR_U32(ctx, 5) != 0;
        SET_GPR_U32(ctx, 4, wide ? 1u : 0u);
        original<kSetScreenWide>(rdram, ctx, runtime);
        applyProjection(rdram, wide, progressive);
    }

    void releaseFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        gripLast = gripDrawn;
        gripDrawn = {};
        // Static menus can draw again without rebuilding a camera.
        const bool wide = selected();
        if (projectionReady && (wide != active() ||
            targetAspect(wide) != desktop_video::widescreenAppliedAspect.load(std::memory_order_relaxed)))
            refreshProjection(rdram);
        original<kReleaseFrame>(rdram, ctx, runtime);
    }

    void getOption(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool wideOption = GPR_U32(ctx, 4) == kWideOptionIndex;
        original<kGetOption>(rdram, ctx, runtime);
        if (wideOption)
            SET_GPR_U32(ctx, 2, selected() ? 1u : 0u);
    }

    float uiScale()
    {
        return hostmenu::kOriginalAspect / desktop_video::widescreenAppliedAspect.load(std::memory_order_relaxed);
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

    bool isGripCoordinate(uint32_t caller)
    {
        return caller >= 0x013F6B20u && caller < 0x013F8AA0u;
    }

    bool isUiCoordinate(uint32_t caller)
    {
        // Full-frame fades, cinema bars, screen copies, and the title
        // backdrop keep their original screen-wide coordinates.
        return (isSpriteCoordinate(caller) && !(texturedSprite && widescreenBackdropTexture)) || // menu and map sprites
               (caller >= 0x0134B490u && caller < 0x0134B6F8u) || // subtitles
               isGripCoordinate(caller) ||
               (caller >= 0x0114FD00u && caller < 0x011500F8u) || // spriteDraw and variants
               (caller >= 0x01155B98u && caller < 0x01155ED8u);   // window sprites
    }

    // Sprite objects share one default draw routine (0x011143A8), which calls
    // spriteDrawSprite and returns here. Its own saved return PC, above
    // spriteDrawSprite's 0x190-byte frame, tells which object is drawn.
    constexpr uint32_t kObjectSpriteReturn = 0x01114440u;
    constexpr uint32_t kSpriteReturnOffset = 0x168u;
    constexpr uint32_t kSpritePositionOffset = 0x70u; // X in pixels from the center, float
    constexpr uint32_t kObjectReturnOffset = 0x1A8u;
    constexpr uint32_t kWeaponIconReturn = 0x013FA8ECu;  // spriteselweapon
    constexpr uint32_t kWeaponSightReturn = 0x01406E80u; // spriteweaponsight

    bool isWeaponSight(const uint8_t *rdram, uint32_t caller, uint32_t stack)
    {
        return caller >= 0x010A24C0u && caller < 0x010A4120u &&
               Ps2FastRead32(rdram, stack + kSpriteReturnOffset) == kObjectSpriteReturn &&
               Ps2FastRead32(rdram, stack + kObjectReturnOffset) == kWeaponSightReturn;
    }

    int32_t weaponSightCenter(const uint8_t *rdram, uint32_t stack)
    {
        // The sight's position comes from the world through the wide camera
        // matrix, so it is already right. Only its width needs correcting.
        constexpr int32_t center = 2048 * 16; // GS 12.4
        const float x = std::bit_cast<float>(Ps2FastRead32(rdram, stack + kSpritePositionOffset));
        return std::abs(x) < 2048.0f ? center + static_cast<int32_t>(std::lround(x * 16.0f)) : center;
    }

    bool isPlayerHudSprite(const uint8_t *rdram, uint32_t caller, uint32_t stack)
    {
        // The SCUS player life bar and weapon selector call these shared
        // sprite routines indirectly. Their saved return PCs distinguish them
        // from the boss bar, map, and menus that use the same sprite routines.
        struct SpriteFrame
        {
            uint32_t end;
            uint32_t returnOffset;
        };
        constexpr SpriteFrame frames[] = {
            {0x010A4120u, kSpriteReturnOffset}, // spriteDrawSpriteTexNoSet and spriteDrawSprite
            {0x010A43C8u, 0x000u}, // register setup helper, no vertices
            {0x010A45F0u, 0x000u}, // setVertexPos, no GS writes
            {0x010A4890u, 0x028u}, // spriteDrawSpriteUV
            {0x010A4B38u, 0x040u}, // spriteDrawSpriteST
            {0x010A4ED0u, 0x020u}, // spriteDrawSpriteUV2
            {0x010A5270u, 0x038u}, // spriteDrawSpriteST2
        };
        if (!isSpriteCoordinate(caller))
            return false;
        for (const SpriteFrame &frame : frames)
        {
            if (caller >= frame.end)
                continue;
            if (!frame.returnOffset)
                return false;
            const uint32_t drawCaller = Ps2FastRead32(rdram, stack + frame.returnOffset);
            // The equipped weapon's icon beside the grip gauge is a sprite object.
            if (drawCaller == kObjectSpriteReturn && frame.returnOffset == kSpriteReturnOffset)
                return Ps2FastRead32(rdram, stack + kObjectReturnOffset) == kWeaponIconReturn;
            return drawCaller == 0x013F92A4u || drawCaller == kWeaponIconReturn;
        }
        return false;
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
            widescreenBackdropTexture = active() && isSpriteCoordinate(GPR_U32(ctx, 31)) &&
                                        isWidescreenBackdrop(rdram, GPR_U32(ctx, 4));
        original<kTexTransRequest>(rdram, ctx, runtime);
    }

    uint64_t placeGrip(uint64_t value)
    {
        // XYZ registers keep X in bits 0-15 and Y in bits 16-31.
        const int32_t x = static_cast<int32_t>(value & 0xFFFFu);
        const int32_t y = static_cast<int32_t>((value >> 16) & 0xFFFFu);
        gripDrawn.left = std::min(gripDrawn.left, x);
        gripDrawn.right = std::max(gripDrawn.right, x);
        gripDrawn.top = std::min(gripDrawn.top, y);
        gripDrawn.bottom = std::max(gripDrawn.bottom, y);
        if (gripLast.empty())
            return value;
        // Shrink the gauge toward its lower right corner, and move that
        // corner clear of the icon and the bar. A small gauge keeps its place.
        const double height = std::max(1, gripLast.bottom - gripLast.top);
        const double scale = std::min(1.0, kGripHeight / height);
        const int32_t right = std::min(gripLast.right, kGripRight);
        const int32_t bottom = std::min(gripLast.bottom, kGripBottom);
        const auto px = static_cast<int32_t>(std::lround(right + (x - gripLast.right) * scale));
        const auto py = static_cast<int32_t>(std::lround(bottom + (y - gripLast.bottom) * scale));
        return (value & ~uint64_t{0xFFFFFFFFu}) |
               static_cast<uint64_t>(std::clamp(px, 0, 0xFFFF)) |
               (static_cast<uint64_t>(std::clamp(py, 0, 0xFFFF)) << 16);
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
        if (!active() || (reg != 0x4u && reg != 0x5u && reg != 0xCu && reg != 0xDu) ||
            !(loading || isUiCoordinate(caller)))
            return original<kGsReg>(rdram, ctx, runtime);

        const uint64_t value = GPR_U64(ctx, 5);
        const uint64_t placed = isGripCoordinate(caller) ? placeGrip(value) : value;
        constexpr int32_t center = 2048 * 16; // GS 12.4
        constexpr int32_t right = center + (512 / 2) * 16;
        // Scale around the right edge to keep the player HUD and loading
        // indicator's original margins and proportions on wider displays.
        const bool rightAligned = loading || isGripCoordinate(caller) ||
                                 isPlayerHudSprite(rdram, caller, GPR_U32(ctx, 29));
        const bool weaponSight = isWeaponSight(rdram, caller, GPR_U32(ctx, 29));
        const int32_t anchor = rightAligned ? right :
                               weaponSight ? weaponSightCenter(rdram, GPR_U32(ctx, 29)) : center;
        // Some menus park sprites past the right edge of the 4:3 frame, such
        // as a stray glyph on the memory card screen. Scaling them toward the
        // center would bring them into a wider picture, so they keep their place.
        if (isSpriteCoordinate(caller) && !rightAligned && !weaponSight)
        {
            if (spriteFirstVertex)
                spriteBeyondFrame = static_cast<int32_t>(value & 0xFFFFu) >= right;
            spriteFirstVertex = false;
            if (spriteBeyondFrame)
                return original<kGsReg>(rdram, ctx, runtime);
        }
        const auto x = static_cast<int32_t>(placed & 0xFFFFu) - anchor;
        SET_GPR_U64(ctx, 5, (placed & ~uint64_t{0xFFFFu}) | static_cast<uint64_t>(anchor + uiX(x, uiScale())));
        original<kGsReg>(rdram, ctx, runtime);
        SET_GPR_U64(ctx, 5, value);
    }

    void fontCoordinates(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t caller = GPR_U32(ctx, 31);
        const uint32_t output = GPR_U32(ctx, 4) & PS2_RAM_MASK & ~0xFu;
        original<kFtoi4>(rdram, ctx, runtime);
        if (!active() || caller < 0x0108FF60u || caller >= 0x010905A0u)
            return;

        // Two relative X values in the font's packed (x0, y0, x1, y1).
        const float scale = uiScale();
        for (const uint32_t offset : {0u, 8u})
        {
            int32_t x;
            std::memcpy(&x, rdram + output + offset, sizeof(x));
            x = uiX(x, scale);
            std::memcpy(rdram + output + offset, &x, sizeof(x));
        }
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
        if (!runtime.hasFunction(kSetScreenWide))
            return;
        projectionReady = false;
        widescreenBackdropTexture = false;
        texturedSprite = false;
        desktop_video::widescreenAppliedAspect.store(hostmenu::kOriginalAspect, std::memory_order_relaxed);
        hostmenu::settings().widescreenActive.store(false, std::memory_order_relaxed);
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

#endif

namespace sotc_widescreen
{
namespace
{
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

#if defined(__ANDROID__)
        const float aspect = ps2x::android::activeWidescreenAspect();
        const float scale = aspect > 0.0f ? ps2x::android::kOriginalAspect / aspect : 1.0f;
#else
        const float scale = active() ? uiScale() : 1.0f;
#endif
        if (scale == 1.0f)
            return original<kGlVertex2f>(rdram, ctx, runtime);

        const float x = ctx->f[12];
        ctx->f[12] = x * scale;
        original<kGlVertex2f>(rdram, ctx, runtime);
        ctx->f[12] = x;
    }
}
}
