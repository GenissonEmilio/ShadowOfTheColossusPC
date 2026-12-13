// ROM-free exercise of the installed guest hooks and the desktop fitter.
#include "../../game/overrides/sotc_widescreen.cpp"
#include "runtime/desktop_video.h"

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

int main()
{
    using namespace sotc_widescreen;
    std::vector<uint8_t> rdram(kProgressiveOption + 4);
    const auto ratio = [&] {
        uint32_t bits;
        std::memcpy(&bits, rdram.data() + kWideRatio, sizeof(bits));
        return bits;
    };
    auto &settings = hostmenu::settings();
    R5900Context ctx{};
    original<kReleaseFrame> = [](uint8_t *, R5900Context *context, PS2Runtime *) {
        SET_GPR_U32(context, 2, 1u);
    };
    settings.screenMode = hostmenu::kScreenWidescreen;
    releaseFrame(rdram.data(), &ctx, nullptr);
    assert(!active() && ratio() == 0u && GPR_U32(&ctx, 2) == 1u); // Game camera is not initialized.
    refreshProjection(rdram.data());
    assert(active() && ratio() == 0x3FAAAAAAu);
    assert(desktop_video::widescreenAppliedAspect == hostmenu::kWidescreenAspect);
    assert(uiX(-4096, uiScale()) == -3072 && uiX(0, uiScale()) == 0 && uiX(4096, uiScale()) == 3072);
    rdram[kProgressiveOption] = 1;
    refreshProjection(rdram.data());
    assert(active() && ratio() == 0x3F800000u);

    constexpr float ultrawide = 8.0f / 3.0f;
    desktop_video::widescreenTargetAspect = ultrawide;
    assert(uiScale() == 0.75f); // A pending resize has not reached the guest camera.
    releaseFrame(rdram.data(), &ctx, nullptr); // The static menu may not call the camera.
    assert(std::bit_cast<float>(ratio()) == 1.5f);
    assert(desktop_video::widescreenAppliedAspect == ultrawide && uiX(4096, uiScale()) == 2048);
    rdram[kProgressiveOption] = 0;
    refreshProjection(rdram.data());
    assert(std::bit_cast<float>(ratio()) == 2.0f);

    original<kSetScreenWide> = [](uint8_t *, R5900Context *context, PS2Runtime *) {
        assert(GPR_U32(context, 4) == 1u);
    };
    desktop_video::widescreenTargetAspect = hostmenu::kOriginalAspect;
    SET_GPR_U32(&ctx, 5, 1u);
    setScreenWide(rdram.data(), &ctx, nullptr);
    assert(active() && ratio() == 0x3F400000u && uiScale() == 1.0f);

    settings.screenMode = hostmenu::kScreenFit;
    rdram[kProgressiveOption] = 1;
    refreshProjection(rdram.data());
    assert(!active() && ratio() == 0x3F400000u);
    assert(desktop_video::widescreenAppliedAspect == hostmenu::kOriginalAspect && uiScale() == 1.0f);
    rdram[kProgressiveOption] = 0;
    refreshProjection(rdram.data());
    assert(!active() && ratio() == 0x3F800000u);

    assert(isUiCoordinate(0x013F6B24u)); // HUD
    assert(isUiCoordinate(0x0134B494u)); // subtitle
    assert(!isUiCoordinate(0x0108A58Cu)); // cinema bar
    assert(!isUiCoordinate(0x0108A40Cu)); // fade
    assert(!isUiCoordinate(0x010F37CCu)); // screen copy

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
    settings.screenMode = hostmenu::kScreenWidescreen;
    desktop_video::widescreenTargetAspect = hostmenu::kWidescreenAspect;
    refreshProjection(rdram.data());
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
    assert(xyz(0x013F6B24u, 5u, 0x8C00u) == 0x8900u); // HUD uses the center.
    desktop_video::widescreenTargetAspect = ultrawide;
    refreshProjection(rdram.data());
    assert(xyz(loadingVertex, 5u, 0x8C00u) == 0x8E00u);
    assert(xyz(0x013F6B24u, 5u, 0x8C00u) == 0x8600u);
    settings.screenMode = hostmenu::kScreenFit;
    refreshProjection(rdram.data());
    assert(xyz(loadingVertex, 5u, 0x8C00u) == 0x8C00u);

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
    std::puts("PASS: guest aspect, UI proportions, full-frame effects and desktop presentation");
}
