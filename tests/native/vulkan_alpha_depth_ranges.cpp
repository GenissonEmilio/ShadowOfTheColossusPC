#include "vulkan/vk_alpha_depth.h"
#include "vulkan/vk_alpha_groups.h"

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
    bool sharedEdgeGroups()
    {
        float clip[16]{};
        clip[0] = clip[5] = clip[10] = clip[15] = 1.0f;
        const auto point = [](float x, float y) {
            Vertex v{};
            v.x = x;
            v.y = y;
            return v;
        };
        const auto a = point(-0.5f, -0.5f), b = point(0.5f, -0.5f);
        const auto c = point(-0.5f, 0.5f), d = point(0.5f, 0.5f);
        std::array<Vertex, 6> strip{a, b, c, b, c, d};
        strip[3].a = 128;
        strip[4].u = 1.0f;
        const auto check = [&](bool pair) {
            std::vector<AlphaGroup> groups{{7, 9}};
            const auto saved = appendSharedEdgeAlphaGroups(reinterpret_cast<const uint8_t *>(strip.data()), 2,
                                                           clip, 512, 448, groups);
            return saved == unsigned(pair) && groups.size() == 1u + saved &&
                   groups[0].first == 7 && groups[0].end == 9 &&
                   (!pair || (groups[1].first == 0 && groups[1].end == 2));
        };
        if (!check(true))
            return false;
        for (auto last : {a, point(1.2f, 0.5f), point(0, 0), point(0.00001f, 0.00001f)})
        {
            strip[5] = last; // Fold, viewport clipping, degeneracy, uncertain edge.
            if (!check(false))
                return false;
        }
        strip[5] = d;
        strip[4].z = 0.25f; // Same projection, different shared position.
        if (!check(false))
            return false;
        strip[4] = c;
        clip[11] = 1.0f;
        strip[5].z = -0.95f; // w = 0.05 lies behind the near plane.
        if (!check(false))
            return false;
        clip[11] = 0;
        // A disjoint pair follows a shared-edge pair. Its first vertex repeats
        // C, so the original strip planner starts a new range at triangle 2.
        const Vertex mixedStrip[] = {a, b, c, b, c, d, c, point(-0.8f, 0.5f), point(-0.5f, 0.8f),
                                     a, point(-0.8f, -0.5f), point(-0.5f, -0.8f)};
        std::vector<AlphaGroup> groups;
        const auto saved = appendSharedEdgeAlphaGroups(reinterpret_cast<const uint8_t *>(mixedStrip), 4,
                                                       clip, 512, 448, groups);
        return saved == 2 && groups.size() == 2 && groups[0].first == 0 && groups[0].end == 2 &&
               groups[1].first == 2 && groups[1].end == 4;
    }
}

int main()
{
    if (!sharedEdgeGroups())
    {
        std::fputs("FAIL: Vulkan shared-edge alpha groups\n", stderr);
        return 1;
    }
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
