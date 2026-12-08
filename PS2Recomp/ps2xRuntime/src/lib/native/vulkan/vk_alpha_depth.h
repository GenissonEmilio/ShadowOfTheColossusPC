#pragma once

#include "runtime/native_renderer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace native_renderer::vulkan
{
    struct AlphaRange
    {
        uint8_t min = 255, max = 0;

        constexpr void include(uint8_t alpha)
        {
            min = std::min(min, alpha);
            max = std::max(max, alpha);
        }
    };

    inline AlphaRange meshAlphaRange(const uint8_t *vertices, uint32_t count, size_t stride = sizeof(Vertex))
    {
        AlphaRange result;
        // Every index references this vertex array. Unused vertices can only widen the range.
        for (uint32_t index = 0; index < count; ++index)
            result.include(vertices[size_t(index) * stride + offsetof(Vertex, a)]);
        return result;
    }

    struct TextureAlphaRanges
    {
        AlphaRange base, allLevels;

        constexpr AlphaRange forMaxLod(float maxLod) const { return maxLod == 0.0f ? base : allLevels; }
    };

    inline TextureAlphaRanges textureAlphaRanges(const uint8_t *pixels, size_t baseBytes, size_t totalBytes)
    {
        TextureAlphaRanges result;
        for (size_t offset = 3; offset < baseBytes; offset += 4)
            result.base.include(pixels[offset]);
        result.allLevels = result.base;
        for (size_t offset = baseBytes + 3; offset < totalBytes; offset += 4)
            result.allLevels.include(pixels[offset]);
        return result;
    }

    enum class FramebufferAlphaTest : uint8_t { Mixed, AllPass, AllFail };

    inline constexpr AlphaRange UntexturedAlpha{128, 128};

    constexpr FramebufferAlphaTest classifyFramebufferAlpha(AlphaRange vertices, AlphaRange texels,
                                                           float opacity, uint8_t reference)
    {
        if (reference == 0)
            return FramebufferAlphaTest::AllPass;
        if (!(opacity >= 0.0f && opacity <= 2.0f) || vertices.min > vertices.max || texels.min > texels.max)
            return FramebufferAlphaTest::Mixed;

        // The shaders multiply the normalized vertex by 255 / 128 and the sampled
        // alpha by 255. Neither stage rounds to a GS byte before the comparison.
        // Interpolation and linear mip sampling stay inside the respective extrema.
        // A margin leaves boundary values to the shader's own floating point test.
        constexpr float margin = 0.01f;
        const float scale = opacity / 128.0f;
        if (float(vertices.min) * texels.min * scale >= float(reference) + margin)
            return FramebufferAlphaTest::AllPass;
        if (float(vertices.max) * texels.max * scale < float(reference) - margin)
            return FramebufferAlphaTest::AllFail;
        return FramebufferAlphaTest::Mixed;
    }
}
