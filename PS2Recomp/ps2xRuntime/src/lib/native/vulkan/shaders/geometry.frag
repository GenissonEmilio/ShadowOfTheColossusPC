#version 450
#extension GL_GOOGLE_include_directive : require

#include "geometry_uniforms.glsl"

layout(set = 0, binding = 0) uniform sampler2D modelTexture;
layout(set = 1, binding = 1) uniform sampler2D backgroundTexture;
layout(constant_id = 0) const bool depthOnly = false;

layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 colour;
layout(location = 2) in float depth;
layout(location = 3) in float fogTimesW;

layout(location = 0) out vec4 outColour;

void main()
{
    uint textureMode = draw.state.x;
    if (textureMode == TextureScreenCopy || textureMode == TexturePrevious)
    {
        vec4 rgba = vec4(texture(modelTexture, uv).rgb, 1.0) * colour;
        if (textureMode == TextureScreenCopy && rgba.a < 0.02)
            discard;
        outColour = rgba;
        return;
    }
    if (textureMode == TextureReflection || textureMode == TextureRefraction)
    {
        vec2 screen = gl_FragCoord.xy / draw.screenSize.xy;
        vec4 tint = draw.debugColour;
        if (textureMode == TextureReflection)
        {
            float rippleHeight = draw.textureParams.y;
            if (rippleHeight > 0.0)
            {
                float band = floor(clamp(screen.y, 0.0, 0.999) * 32.0);
                screen.x += (sin(2.0 * (12.0 * band + draw.textureParams.x) * 75.39822 / rippleHeight) + 1.0)
                          * (6.4 * band / rippleHeight + 0.2) / 256.0;
            }
            tint *= colour;
        }
        outColour = clamp(vec4(texture(modelTexture, screen).rgb * tint.rgb, tint.a), 0.0, 1.0);
        return;
    }

    // Without a texture the GS takes RGB directly from the vertex bytes.
    vec4 texel = vec4(vec3(128.0 / 255.0), 128.0 / 255.0);
    if (textureMode != 0u)
    {
        float maxLod = draw.textureParams.z;
        if (maxLod < 0.0)
            texel = texture(modelTexture, uv);
        else
        {
            float lod = clamp(log2(max(depth, 0.001)) * draw.textureParams.y
                              + draw.textureParams.x, 0.0, maxLod);
            texel = textureLod(modelTexture, uv, lod);
        }
    }

    // TEST uses the full GS alpha byte; the blend factor saturates at 0x80.
    float gsAlpha = clamp(texel.a * 255.0 * colour.a, 0.0, 255.0);
    if (depthOnly)
    {
        if (gsAlpha < float(draw.alphaReference))
            discard;
        // This pass has colour writes masked by the graphics pipeline.
        outColour = vec4(0.0);
        return;
    }

    float blendAlpha = min(gsAlpha / 128.0, 1.0);
    // FB_ONLY's colour pass retains failing alpha-test fragments.
    if (draw.state.w == AlphaCutout && blendAlpha < 0.02)
        discard;

    if (draw.debugColour.w > 0.0)
    {
        outColour = vec4(draw.debugColour.rgb, 1.0);
        return;
    }

    vec3 rgb = clamp(texel.rgb * colour.rgb, vec3(0.0), vec3(1.0));
    if (draw.state.z != 0u)
        rgb = mix(draw.fog.rgb, rgb, fogTimesW * gl_FragCoord.w);
    if (draw.depthFog.w > 0.0)
    {
        float amount = clamp((depth - draw.depthFog.x) / draw.depthFog.y, 0.0, 1.0);
        if (draw.depthFog.z > 0.0)
            amount = floor(amount * draw.depthFog.z) / draw.depthFog.z;
        rgb = mix(rgb, texture(backgroundTexture, gl_FragCoord.xy / draw.screenSize.xy).rgb, amount);
    }
    outColour = vec4(rgb, blendAlpha);
}
