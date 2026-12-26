// ROM-free exercise of shared guest hooks and desktop/mobile presentation.
#include "../../game/overrides/sotc_widescreen.cpp"
#include "../../PS2Recomp/ps2xRuntime/src/lib/android_screen_presentation.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_widescreen.h"

#include <cassert>
#include <cmath>
#include <cstdio>

namespace hostmenu
{
    Settings &settings()
    {
        static Settings settings;
        return settings;
    }
}

#if defined(__ANDROID__)
namespace ps2x::android
{
    static float fixtureRequestedAspect = 0.0f;
    static float fixtureAppliedAspect = 0.0f;

    float requestedWidescreenAspect() { return fixtureRequestedAspect; }
    float activeWidescreenAspect() { return fixtureAppliedAspect; }
    void setActiveWidescreenAspect(float aspect) { fixtureAppliedAspect = aspect; }
}
#endif

int main()
{
    using namespace sotc_widescreen;
    std::vector<uint8_t> rdram(kProgressiveOption + 4);
    const auto ratio = [&] {
        uint32_t bits;
        std::memcpy(&bits, rdram.data() + kWideRatio, sizeof(bits));
        return bits;
    };
    const auto selectAspect = [](float aspect) {
#if defined(__ANDROID__)
        ps2x::android::fixtureRequestedAspect = aspect;
#else
        hostmenu::settings().screenMode = aspect > 0.0f ? hostmenu::kScreenWidescreen : hostmenu::kScreenFit;
        if (aspect > 0.0f)
            desktop_video::widescreenTargetAspect = aspect;
#endif
    };
    const auto uiScale = [] {
        const float aspect = appliedAspect();
        return aspect > 0.0f ? hostmenu::kOriginalAspect / aspect : 1.0f;
    };
    R5900Context ctx{};
    original<kReleaseFrame> = [](uint8_t *, R5900Context *context, PS2Runtime *) {
        SET_GPR_U32(context, 2, 1u);
    };
    selectAspect(hostmenu::kWidescreenAspect);
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(appliedAspect() == 0.0f && ratio() == 0u && GPR_U32(&ctx, 2) == 1u); // Game camera is not initialized.
    refreshProjection(rdram.data(), requestedAspect());
    assert(appliedAspect() == hostmenu::kWidescreenAspect && ratio() == 0x3FAAAAAAu);
    assert(uiX(-4096, uiScale()) == -3072 && uiX(0, uiScale()) == 0 && uiX(4096, uiScale()) == 3072);
    rdram[kProgressiveOption] = 1;
    refreshProjection(rdram.data(), requestedAspect());
    assert(appliedAspect() == hostmenu::kWidescreenAspect && ratio() == 0x3F800000u);
#if defined(__ANDROID__)
    // An original interlaced state also has ratio 1.0. Its restored progressive
    // setting still requires recalculating the widescreen interlaced ratio.
    rdram[kProgressiveOption] = 0;
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(appliedAspect() == hostmenu::kWidescreenAspect && ratio() == 0x3FAAAAAAu);
    rdram[kProgressiveOption] = 1;
#endif

    constexpr float ultrawide = 8.0f / 3.0f;
    selectAspect(ultrawide);
    assert(uiScale() == 0.75f); // A pending resize has not reached the guest camera.
    releaseFrame(rdram.data(), &ctx, nullptr); // The static menu may not call the camera.
    assert(std::bit_cast<float>(ratio()) == 1.5f);
    assert(appliedAspect() == ultrawide && uiX(4096, uiScale()) == 2048);
#if defined(__ANDROID__)
    const float restoredRatio = 0.75f; // A state saved using 4:3 progressive mode.
    std::memcpy(rdram.data() + kWideRatio, &restoredRatio, sizeof(restoredRatio));
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(appliedAspect() == ultrawide && std::bit_cast<float>(ratio()) == 1.5f);
#endif
    rdram[kProgressiveOption] = 0;
    refreshProjection(rdram.data(), requestedAspect());
    assert(std::bit_cast<float>(ratio()) == 2.0f);

    original<kSetScreenWide> = [](uint8_t *, R5900Context *context, PS2Runtime *) {
        assert(GPR_U32(context, 4) == 1u);
    };
    selectAspect(hostmenu::kOriginalAspect);
    SET_GPR_U32(&ctx, 5, 1u);
    setScreenWide(rdram.data(), &ctx, nullptr);
    assert(appliedAspect() > 0.0f && ratio() == 0x3F400000u && uiScale() == 1.0f);

    selectAspect(0.0f);
    rdram[kProgressiveOption] = 1;
    refreshProjection(rdram.data(), requestedAspect());
    assert(appliedAspect() == 0.0f && ratio() == 0x3F400000u);
    assert(uiScale() == 1.0f);
    rdram[kProgressiveOption] = 0;
    refreshProjection(rdram.data(), requestedAspect());
    assert(appliedAspect() == 0.0f && ratio() == 0x3F800000u);

    assert(isUiCoordinate(0x013F6B24u)); // HUD
    assert(isUiCoordinate(0x0134B494u)); // subtitle
    assert(!isUiCoordinate(0x0108A58Cu)); // cinema bar
    assert(!isUiCoordinate(0x0108A40Cu)); // fade
    assert(!isUiCoordinate(0x010F37CCu)); // screen copy

    // A late-game grip gauge (measured at the Dried Marsh) is shrunk and kept
    // left of the weapon icon and above the life bar; a small one stays put.
    const auto xy = [](uint64_t value) { return std::pair<int32_t, int32_t>(value & 0xFFFFu, (value >> 16) & 0xFFFFu); };
    gripLast = {34764, 34670, 35891, 35985};
    for (const uint64_t corner : {34764ull | 34670ull << 16, 35891ull | 35985ull << 16})
    {
        const auto [x, y] = xy(placeGrip(corner | 0xABCD00000000ull));
        assert(x <= kGripRight && y <= kGripBottom && x >= 34764 && y >= 34670);
    }
    assert(placeGrip(0xABCD00000000ull | 35891ull | 35985ull << 16) >> 32 == 0xABCDu);
    const auto [bigTop, bigBottom] = std::pair(xy(placeGrip(34764ull | 34670ull << 16)).second, xy(placeGrip(35891ull | 35985ull << 16)).second);
    assert(bigBottom - bigTop <= kGripHeight);
    gripLast = {35000, 35000, 35400, 35400};
    assert(placeGrip(35000ull | 35000ull << 16) == (35000ull | 35000ull << 16));
    assert(placeGrip(35400ull | 35400ull << 16) == (35400ull | 35400ull << 16));
    gripLast = {};
    assert(placeGrip(35891ull | 35985ull << 16) == (35891ull | 35985ull << 16));

    // The GP thread also asks for a frame when the main thread is late. The
    // gauge must keep its size when nothing, or only a part of it, was drawn
    // since the last call.
    gripDrawn = {};
    constexpr uint64_t gripTopLeft = 34764ull | 34670ull << 16, gripBottomRight = 35891ull | 35985ull << 16;
    const auto drawGrip = [&] { return std::pair(placeGrip(gripTopLeft), placeGrip(gripBottomRight)); };
    drawGrip();
    releaseFrame(rdram.data(), &ctx, nullptr);
    const auto fitted = drawGrip();
    assert(xy(fitted.second).second - xy(fitted.first).second <= kGripHeight);
    releaseFrame(rdram.data(), &ctx, nullptr);
    releaseFrame(rdram.data(), &ctx, nullptr); // no frame was drawn
    assert(drawGrip() == fitted);
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(placeGrip(gripTopLeft) == fitted.first);
    releaseFrame(rdram.data(), &ctx, nullptr); // in the middle of the gauge
    assert(placeGrip(gripBottomRight) == fitted.second);
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(drawGrip() == fitted);
    gripDrawn = gripLast = {};
    gripFrames = {};

    constexpr uint32_t resource = 0x100u;
    constexpr uint32_t texture = 0x200u;
    const auto word = [&](uint32_t address, uint32_t value) {
        std::memcpy(rdram.data() + address, &value, sizeof(value));
    };
    word(resource + 0x20u, texture);
    word(texture, 0x324F544Eu); // NTO2
    word(texture + 0x18u, 0x40u);
    word(texture + 0x1Cu, 0x13u); // The texture name follows a 256-entry palette.
    constexpr char background[] = "menu_sandstorm";
    std::memcpy(rdram.data() + texture + 0x40u + 0x400u, background, sizeof(background));
    assert(isWidescreenBackdrop(rdram.data(), resource));
    assert(!isWidescreenBackdrop(rdram.data(), 0u));
    selectAspect(hostmenu::kWidescreenAspect);
    refreshProjection(rdram.data(), requestedAspect());
    original<kTexTransRequest> = [](uint8_t *, R5900Context *, PS2Runtime *) {};
    original<kGsReg> = [](uint8_t *, R5900Context *ctx, PS2Runtime *) { SET_GPR_U64(ctx, 2, GPR_U64(ctx, 5)); };
    ctx.pc = kTexTransRequest;
    SET_GPR_U32(&ctx, 31, 0x010A33C4u);
    SET_GPR_U32(&ctx, 4, resource);
    texTransRequest(rdram.data(), &ctx, nullptr);
    SET_GPR_U32(&ctx, 31, 0x010A34E8u);
    SET_GPR_U32(&ctx, 4, 0u);
    SET_GPR_U32(&ctx, 5, 0x16u); // PRIM sprite with texture mapping
    gsReg(rdram.data(), &ctx, nullptr);
    const auto leftEdge = [&] {
        SET_GPR_U32(&ctx, 4, 5u); // XYZ2
        SET_GPR_U32(&ctx, 5, 0x7000u);
        gsReg(rdram.data(), &ctx, nullptr);
        return GPR_U32(&ctx, 2);
    };
    assert(leftEdge() == 0x7000u);
    rdram[texture + 0x40u + 0x400u] = 'x'; // A regular UI texture keeps centered proportions.
    SET_GPR_U32(&ctx, 31, 0x010A33C4u);
    SET_GPR_U32(&ctx, 4, resource);
    texTransRequest(rdram.data(), &ctx, nullptr);
    assert(leftEdge() == 0x7400u);

    // Game Over portraits keep their overscan while the text remains centered.
    word(texture + 0x1Cu, 0x14u); // Name follows a 16-entry NTO2 palette.
    for (const float aspect : {hostmenu::kWidescreenAspect, ultrawide})
    {
        selectAspect(aspect);
        refreshProjection(rdram.data(), requestedAspect());
        for (const char *name : {"game_over_bg_snake.nto", "game_over_bg_eel.nto",
                                 "game_over_bg_default.nto", "game_over_text.nto"})
        {
            std::memcpy(rdram.data() + texture + 0x40u + 0x40u, name, std::strlen(name) + 1u);
            SET_GPR_U32(&ctx, 31, 0x010A33C4u);
            SET_GPR_U32(&ctx, 4, resource);
            texTransRequest(rdram.data(), &ctx, nullptr);
            SET_GPR_U32(&ctx, 31, 0x010A34E8u);
            SET_GPR_U32(&ctx, 4, 5u);
            SET_GPR_U32(&ctx, 5, 0x8000u - 4915u);
            gsReg(rdram.data(), &ctx, nullptr);
            const uint32_t textOffset = aspect == ultrawide ? 2458u : 3686u;
            const uint32_t offset = std::strstr(name, "_bg_") ? 4915u : textOffset;
            assert(GPR_U32(&ctx, 2) == 0x8000u - offset);
        }
    }
    selectAspect(hostmenu::kWidescreenAspect);
    refreshProjection(rdram.data(), requestedAspect());

    const auto xyz = [&](uint32_t caller, uint32_t reg, uint32_t x) {
        constexpr uint64_t yz = 0x00C0FFEE84560000ull;
        const uint64_t originalValue = yz | x;
        SET_GPR_U32(&ctx, 31, caller);
        SET_GPR_U32(&ctx, 4, reg);
        SET_GPR_U64(&ctx, 5, originalValue);
        gsReg(rdram.data(), &ctx, nullptr);
        assert(GPR_U64(&ctx, 5) == originalValue);
        assert((GPR_U64(&ctx, 2) & ~uint64_t{0xFFFFu}) == yz);
        return GPR_U32(&ctx, 2) & 0xFFFFu;
    };
    constexpr uint32_t loadingVertex = 0x001C2FFCu;
    assert(isLoadingCoordinate(loadingVertex));
    assert(isLoadingCoordinate(0x001C3028u));
    assert(!isLoadingCoordinate(0x001C2DCCu) && !isLoadingCoordinate(0x001C30D0u));
    assert(xyz(loadingVertex, 5u, 0x8C00u) == 0x8D00u);
    assert(xyz(loadingVertex, 5u, 0x9000u) == 0x9000u);
    assert(xyz(loadingVertex, 1u, 0x8C00u) == 0x8C00u); // RGBAQ
    assert(xyz(0x001C30D0u, 5u, 0x8C00u) == 0x8C00u); // Adjacent function

    constexpr uint32_t gripVertex = 0x013F6F20u;
    constexpr uint32_t chargeVertex = 0x013F85F0u;
    assert(xyz(gripVertex, 4u, 0x8C00u) == 0x8D00u);
    assert(xyz(chargeVertex, 4u, 0x8C00u) == 0x8D00u);
    constexpr uint32_t stack = 0x1000u;
    SET_GPR_U32(&ctx, 29, stack);
    constexpr uint32_t lifeBarReturn = 0x013F92A4u;
    constexpr uint32_t weaponReturn = 0x013FA8ECu;
    constexpr uint32_t bossBarReturn = 0x013FA24Cu;
    constexpr uint32_t cursorVertex = 0x010A3F3Cu;
    constexpr uint32_t lifeBarVertex = 0x010A5194u;
    struct SpriteVertex
    {
        uint32_t caller;
        uint32_t returnOffset;
    };
    constexpr SpriteVertex spriteVertices[] = {
        {0x010A30DCu, 0x168u},
        {cursorVertex, 0x168u},
        {0x010A47ACu, 0x28u},
        {0x010A4A68u, 0x40u},
        {0x010A4DE0u, 0x20u},
        {lifeBarVertex, 0x38u},
    };
    for (const SpriteVertex &sprite : spriteVertices)
    {
        for (const uint32_t drawCaller : {lifeBarReturn, weaponReturn})
        {
            word(stack + sprite.returnOffset, drawCaller);
            assert(xyz(sprite.caller, 4u, 0x8C00u) == 0x8D00u);
            assert(xyz(sprite.caller, 4u, 0x8A00u) == 0x8B80u); // Preserve width at 75%.
            assert(xyz(sprite.caller, 1u, 0x8C00u) == 0x8C00u); // RGBAQ
        }
        word(stack + sprite.returnOffset, bossBarReturn);
        assert(xyz(sprite.caller, 4u, 0x8C00u) == 0x8900u);
        word(stack + sprite.returnOffset, 0u);
    }
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8900u);

    // Sprite objects share a draw routine: the weapon icon stays at the right
    // edge, the bow's sight keeps its aimed position, others stay centered.
    word(stack + kSpriteReturnOffset, kObjectSpriteReturn);
    word(stack + kObjectReturnOffset, kWeaponIconReturn);
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8D00u);
    word(stack + kObjectReturnOffset, 0x013F6438u); // spritedisplaytrigger
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8900u);
    word(stack + kObjectReturnOffset, kWeaponSightReturn);
    for (const int32_t x : {-250, 0, 50, 250})
    {
        word(stack + kSpritePositionOffset, std::bit_cast<uint32_t>(static_cast<float>(x)));
        const uint32_t middle = 0x8000u + x * 16;
        assert(xyz(cursorVertex, 4u, middle) == middle);
        assert(xyz(cursorVertex, 4u, middle - 0x100u) == middle - 0xC0u); // Width at 75%.
        assert(xyz(cursorVertex, 4u, middle + 0x100u) == middle + 0xC0u);
    }
    word(stack + kSpriteReturnOffset, 0u);
    word(stack + kObjectReturnOffset, 0u);

    // A sprite that starts right of the 4:3 frame stays out of the picture.
    const auto spritePrim = [&] {
        SET_GPR_U32(&ctx, 31, cursorVertex);
        SET_GPR_U32(&ctx, 4, 0u);
        SET_GPR_U32(&ctx, 5, 0x16u);
        gsReg(rdram.data(), &ctx, nullptr);
    };
    spritePrim();
    assert(xyz(cursorVertex, 4u, 0x9180u) == 0x9180u);
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8C00u); // Rest of the same sprite
    spritePrim();
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8900u);
    assert(xyz(cursorVertex, 4u, 0x9180u) == 0x8D20u); // Straddles the edge
    spritePrim();

    word(stack + 0x38u, lifeBarReturn); // Same sprite stack used by the fruit seam case.
    selectAspect(ultrawide);
    refreshProjection(rdram.data(), requestedAspect());
    assert(xyz(loadingVertex, 5u, 0x8C00u) == 0x8E00u);
    assert(xyz(gripVertex, 4u, 0x8C00u) == 0x8E00u);
    assert(xyz(lifeBarVertex, 4u, 0x8C00u) == 0x8E00u);
    assert(xyz(cursorVertex, 4u, 0x8C00u) == 0x8600u);
    constexpr uint32_t glyphAddress = 0x1000u;
    original<kFtoi4> = [](uint8_t *memory, R5900Context *, PS2Runtime *) {
        constexpr int32_t bounds[] = {-4096, 200, 2048, 400};
        std::memcpy(memory + glyphAddress, bounds, sizeof(bounds));
    };
    SET_GPR_U32(&ctx, 4, glyphAddress);
    SET_GPR_U32(&ctx, 31, 0x0108FF64u);
    fontCoordinates(rdram.data(), &ctx, nullptr);
    int32_t bounds[4];
    std::memcpy(bounds, rdram.data() + glyphAddress, sizeof(bounds));
    assert(bounds[0] == -2048 && bounds[1] == 200 && bounds[2] == 1024 && bounds[3] == 400);
    selectAspect(0.0f);
    refreshProjection(rdram.data(), requestedAspect());
    assert(xyz(loadingVertex, 5u, 0x8C00u) == 0x8C00u);
    assert(xyz(gripVertex, 4u, 0x8C00u) == 0x8C00u);
    assert(xyz(lifeBarVertex, 4u, 0x8C00u) == 0x8C00u);

    original<kGlVertex2f> = [](uint8_t *, R5900Context *ctx, PS2Runtime *) {
        ctx->f[0] = ctx->f[12];
        assert(ctx->f[13] == 17.25f);
    };
    const auto trailX = [&](uint32_t caller, int32_t x, uint32_t pc = kGlVertex2f) {
        ctx.pc = pc;
        SET_GPR_U32(&ctx, 31, caller);
        const float inputX = static_cast<float>(x) / 16.0f;
        ctx.f[12] = inputX;
        ctx.f[13] = 17.25f;
        mapTrailVertex(rdram.data(), &ctx, nullptr);
        assert(ctx.f[12] == inputX && ctx.f[13] == 17.25f);
        return static_cast<uint32_t>(0x8000 + static_cast<int32_t>(ctx.f[0] * 16.0f));
    };
    constexpr uint32_t trailVertices[] = {0x01407850u, 0x01407A30u, 0x01407C40u, 0x01407C6Cu};
    for (const float aspect : {hostmenu::kWidescreenAspect, ultrawide, hostmenu::kOriginalAspect, 0.0f})
    {
        selectAspect(aspect);
        refreshProjection(rdram.data(), requestedAspect());
        for (const uint32_t caller : trailVertices)
            for (const int32_t x : {-3072, -336, 0, 1248, 3520}) // Pan and zoom change the input position.
                assert(trailX(caller, x) == xyz(cursorVertex, 4u, static_cast<uint32_t>(0x8000 + x)));
        assert(trailX(0x01085910u, 1248) == 0x84E0u); // A different immediate-mode draw.
        assert(trailX(trailVertices[0], 1248, kGlVertex2f + 0x20u) == 0x84E0u); // A continuation.
    }

    const auto view = [](int width, int height, hostmenu::ScreenMode mode) {
        return desktop_video::destination(width, height, 512, 448, mode);
    };
    const auto expect = [](Rectangle actual, Rectangle expected) {
        const auto equal = [](float a, float b) { return std::abs(a - b) < 0.01f; };
        assert(equal(actual.x, expected.x) && equal(actual.y, expected.y));
        assert(equal(actual.width, expected.width) && equal(actual.height, expected.height));
    };
    expect(view(1920, 1080, hostmenu::kScreenWidescreen), {0, 0, 1920, 1080});
    expect(view(3440, 1440, hostmenu::kScreenWidescreen), {440, 0, 2560, 1440});
    expect(view(800, 600, hostmenu::kScreenWidescreen), {0, 75, 800, 450});
    expect(view(1920, 1080, hostmenu::kScreenFit), {240, 0, 1440, 1080});
    expect(view(3440, 1440, hostmenu::kScreenStretch), {0, 0, 3440, 1440});
    expect(view(1920, 1080, hostmenu::kScreenInteger), {448, 92, 1024, 896});
    desktop_video::updateWidescreenTarget(3440, 1440);
    const auto aspect = desktop_video::widescreenTargetAspect.load();
    expect(desktop_video::destination(3440, 1440, 512, 448, hostmenu::kScreenWidescreen, aspect),
           {0, 0, 3440, 1440});
    desktop_video::updateWidescreenTarget(0, 0);
    assert(desktop_video::widescreenTargetAspect == aspect);
    desktop_video::updateWidescreenTarget(800, 900);
    assert(desktop_video::widescreenTargetAspect == hostmenu::kOriginalAspect);
    expect(desktop_video::destination(800, 900, 512, 448, hostmenu::kScreenWidescreen,
                                     desktop_video::widescreenTargetAspect),
           {0, 150, 800, 600});
    const auto androidView = [](int width, int height, int sourceWidth, int sourceHeight,
                                int mode, float guestAspect, bool movie) {
        const int presentation = ps2x::android::presentationScreenMode(mode, movie, guestAspect);
        return desktop_video::destination(width, height, sourceWidth, sourceHeight, presentation, guestAspect);
    };
    constexpr float phoneAspect = 2400.0f / 1080.0f;
    constexpr float tabletAspect = 2304.0f / 1440.0f;
    expect(androidView(2400, 1080, 512, 448, hostmenu::kScreenFit, phoneAspect, false), {0, 0, 2400, 1080});
    expect(androidView(2400, 1080, 1024, 896, hostmenu::kScreenFit, phoneAspect, false), {0, 0, 2400, 1080});
    expect(androidView(2304, 1440, 512, 448, hostmenu::kScreenFit, tabletAspect, false), {0, 0, 2304, 1440});
    expect(androidView(1600, 1200, 512, 448, hostmenu::kScreenFit, 0.0f, false), {0, 0, 1600, 1200});
    expect(androidView(2400, 1080, 512, 448, hostmenu::kScreenFit, 0.0f, false), {480, 0, 1440, 1080});
    expect(androidView(2400, 1080, 512, 448, hostmenu::kScreenFit, hostmenu::kWidescreenAspect, false),
           {240, 0, 1920, 1080}); // Phone resize awaits the guest's new projection.
    expect(androidView(2400, 1080, 512, 448, hostmenu::kScreenStretch, 0.0f, false), {0, 0, 2400, 1080});
    expect(androidView(2400, 1080, 512, 448, hostmenu::kScreenInteger, 0.0f, false), {688, 92, 1024, 896});
    for (const int mode : {hostmenu::kScreenFit, hostmenu::kScreenWidescreen,
                           hostmenu::kScreenStretch, hostmenu::kScreenInteger})
        expect(androidView(2400, 1080, 512, 448, mode, phoneAspect, true), {480, 0, 1440, 1080});
    assert(desktop_video::clampWidescreenAspect(5.0f) == 32.0f / 9.0f);
    assert(desktop_video::clampWidescreenAspect(1.0f) == hostmenu::kOriginalAspect);
    std::puts("PASS: guest aspect, UI proportions, full-frame effects and desktop/Android presentation");
}
