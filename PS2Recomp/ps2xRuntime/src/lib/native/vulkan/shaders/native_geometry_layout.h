#pragma once

#include <cstddef>
#include <cstdint>

namespace native_renderer::vulkan_shaders
{
    inline constexpr uint32_t kLightNone = 0;
    inline constexpr uint32_t kLightDiffuse = 1;
    inline constexpr uint32_t kLightFresnel = 2;

    inline constexpr uint32_t kAlphaCutout = 0;
    inline constexpr uint32_t kAlphaFramebufferOnly = 1;
    inline constexpr uint32_t kAlphaDepthOnly = 2;

    inline constexpr uint32_t kTextureNone = 0;
    inline constexpr uint32_t kTextureModel = 1;
    inline constexpr uint32_t kTextureReflection = 2;
    inline constexpr uint32_t kTextureRefraction = 3;
    inline constexpr uint32_t kTextureScreenCopy = 4;
    inline constexpr uint32_t kTexturePrevious = 5;

    // std140, set 1 binding 0. Match geometry_uniforms.glsl.
    struct alignas(16) GeometryUniforms
    {
        float clip[16];       // Column-major model-to-clip matrix.
        float directions[16]; // Light directions, or model-view for water's Fresnel.
        float colours[16];    // Three light colours and the ambient colour.
        float material[4];    // Opacity, UV offset U, UV offset V, unused.
        float fog[4];         // RGB, vertex fog base.
        float texture[4];     // LOD K and scale (ripple t and H for reflection), max LOD, vertex fog scale.
        float debug[4];       // Reflection/refraction tint, or debug RGB and enable.
        uint32_t state[4];    // Texture mode, light mode, vertex fog (0/1), alpha mode.
        uint32_t alphaReference;
        uint32_t paletteOffset; // First qword of the draw's skin palette.
        uint32_t padding[2];
        float depthFog[4];    // Start, width, steps, enabled.
        float screenSize[4];  // Render width and height.
    };

    static_assert(sizeof(GeometryUniforms) == 320);
    static_assert(offsetof(GeometryUniforms, directions) == 64);
    static_assert(offsetof(GeometryUniforms, colours) == 128);
    static_assert(offsetof(GeometryUniforms, material) == 192);
    static_assert(offsetof(GeometryUniforms, fog) == 208);
    static_assert(offsetof(GeometryUniforms, texture) == 224);
    static_assert(offsetof(GeometryUniforms, debug) == 240);
    static_assert(offsetof(GeometryUniforms, state) == 256);
    static_assert(offsetof(GeometryUniforms, alphaReference) == 272);
    static_assert(offsetof(GeometryUniforms, paletteOffset) == 276);
    static_assert(offsetof(GeometryUniforms, depthFog) == 288);
    static_assert(offsetof(GeometryUniforms, screenSize) == 304);
}
