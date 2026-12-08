#include "vulkan/vk_alpha_depth.h"

#include <cstdio>
#include <limits>

namespace
{
    using native_renderer::Vertex;
    using namespace native_renderer::vulkan;

    constexpr auto mixed = FramebufferAlphaTest::Mixed;
    constexpr auto pass = FramebufferAlphaTest::AllPass;
    constexpr auto fail = FramebufferAlphaTest::AllFail;

    static_assert(classifyFramebufferAlpha({0, 255}, {0, 255}, 1.0f, 0) == pass);
    static_assert(classifyFramebufferAlpha({64, 64}, UntexturedAlpha, 1.0f, 64) == mixed);
    static_assert(classifyFramebufferAlpha({64, 64}, {255, 255}, 0.5f, 64) == fail);
    static_assert(classifyFramebufferAlpha({128, 128}, {128, 128}, 1.0f, 120) == pass);
    static_assert(classifyFramebufferAlpha({0, 255}, {128, 128}, 0.0f, 1) == fail);
    static_assert(classifyFramebufferAlpha({255, 255}, {255, 255}, 1.0f, 255) == pass);
    static_assert(classifyFramebufferAlpha({63, 65}, UntexturedAlpha, 1.0f, 64) == mixed);
    static_assert(classifyFramebufferAlpha({128, 128}, {128, 128}, -1.0f, 1) == mixed);
    static_assert(classifyFramebufferAlpha({128, 128}, {128, 128}, std::numeric_limits<float>::quiet_NaN(), 1) == mixed);
}

int main()
{
    // A 2x2 base and a 1x1 mip, with RGB intentionally outside all alpha ranges.
    constexpr uint8_t pixels[] = {
        0, 255, 0, 224, 0, 255, 0, 225, 0, 255, 0, 226, 0, 255, 0, 223,
        0, 255, 0, 32,
    };
    Vertex vertices[3]{};
    vertices[0].a = 128;
    vertices[1].a = 220;
    vertices[2].a = 127;
    const auto mesh = meshAlphaRange(reinterpret_cast<const uint8_t *>(vertices), 3);
    const auto texture = textureAlphaRanges(pixels, 16, sizeof(pixels));
    if (mesh.min != 127 || mesh.max != 220 || texture.base.min != 223 || texture.base.max != 226 ||
        texture.allLevels.min != 32 || texture.allLevels.max != 226 ||
        classifyFramebufferAlpha(mesh, texture.forMaxLod(0.0f), 1.0f, 128) != pass ||
        classifyFramebufferAlpha(mesh, texture.forMaxLod(0.5f), 1.0f, 128) != mixed)
    {
        std::fputs("FAIL: Vulkan framebuffer-only alpha ranges\n", stderr);
        return 1;
    }
    std::puts("PASS: Vulkan framebuffer-only alpha ranges");
    return 0;
}
