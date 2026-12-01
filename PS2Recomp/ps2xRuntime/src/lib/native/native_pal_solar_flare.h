#pragma once

#include <array>
#include <cstdint>

namespace native_renderer::detail
{
    struct PalSolarFlare
    {
        // The guest emits each fan as a centre and 33 rim vertices.
        static constexpr uint32_t fanCount = 5, fanVertices = 34;
        enum SpriteIndex : uint32_t
        {
            Reduce256, Reduce128, Reduce64, ApplyHistory, BlurBase,
            BlurFirst, BlurLast = BlurFirst + 3,
            ZoomFirst, ZoomLast = ZoomFirst + 3, Enlarge128, Enlarge256, Composite, SpriteCount
        };
        static constexpr uint32_t blurSprites = ((1u << (BlurLast + 1)) - 1u) & ~((1u << ApplyHistory) - 1u);
        static constexpr uint32_t requiredSprites = ((1u << SpriteCount) - 1u) & ~blurSprites;

        struct Vertex
        {
            float x = 0, y = 0;
            uint32_t color = 0;
        };
        struct Sprite
        {
            std::array<float, 4> rect{}, uv{}, color{};
        };

        std::array<Vertex, fanCount * fanVertices> vertices{};
        std::array<Sprite, SpriteCount> sprites{};
        uint32_t vertexCount = 0, spriteMask = 0;
        uint32_t drawWidth = 0, drawHeight = 0, z = 0;
        float zA = 0, zB = 0, strength = 1;
        bool enabled = false;
        bool resetHistory = false;
        bool fadeHistory = false;
    };

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    // The OpenGL recording thread consumes this with its next frame submission.
    void stagePalSolarFlare(const PalSolarFlare *flare);
#else
    inline void stagePalSolarFlare(const PalSolarFlare *) {}
#endif
}
