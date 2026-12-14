#version 450
#extension GL_GOOGLE_include_directive : require

#include "effects_push.glsl"

layout(set = 0, binding = 0) uniform sampler2D sourceColour;
layout(set = 0, binding = 1) uniform sampler2D sourceDepth;
layout(set = 0, binding = 2) uniform sampler2D historyColour;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColour;

// The renderer stores window depth as 1 - 0.1 / clip.w.
float bloomMask(ivec2 at)
{
    float d = texelFetch(sourceDepth, at, 0).r;
    float z = d >= 1.0 ? 0.0 : effect.values.y + effect.values.z * (1.0 - d) / 0.1;
    return z <= effect.values.x + 1.0 ? 1.0 : 0.0;
}

float reduceBloomMask()
{
    ivec2 size = textureSize(sourceDepth, 0);
    // The legacy GL chain groups 4 rows starting from the bottom of the picture.
    ivec2 base = ivec2(vec2(uv.x, 1.0 - uv.y) * vec2(size)) & ~3;
    float sum = 0.0;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
        {
            ivec2 at = min(base + ivec2(x, y), size - 1);
            at.y = size.y - 1 - at.y;
            sum += bloomMask(at);
        }
    return sum / 16.0;
}

float reduceGsBloomMask()
{
    ivec2 size = textureSize(sourceDepth, 0);
    // The GS mask is 256 x 256 and addressed in 512 x 448 picture pixels.
    vec2 t = (floor(gl_FragCoord.xy) + 0.5) * vec2(2.0, 1.75) - 0.5;
    vec2 base = floor(t), f = t - base;
    float mask[4];
    for (int k = 0; k < 4; ++k)
    {
        vec2 at = clamp(base + vec2(k & 1, k >> 1), vec2(0.0), vec2(511.0, 447.0));
        vec2 px = (at + 0.5) * vec2(size) / vec2(512.0, 448.0);
        ivec2 sampleAt = ivec2(min(px.x, float(size.x - 1)), float(size.y - 1) - px.y);
        sampleAt.y = size.y - 1 - max(sampleAt.y, 0);
        mask[k] = bloomMask(sampleAt);
    }
    return mix(mix(mask[0], mask[1], f.x), mix(mask[2], mask[3], f.x), f.y);
}

vec3 colourBytes(vec3 colour)
{
    return floor(colour * 255.0 + 0.001);
}

vec3 gsBloomBlur()
{
    float size = effect.values.x;
    float scale = 64.0 / size;
    vec2 p = floor(gl_FragCoord.xy);
    vec3 acc = colourBytes(texture(sourceColour, (p + 0.5) * scale / 64.0).rgb);
    const vec2 shifts[12] = vec2[12](vec2(-1, 0), vec2(1, 0), vec2(0, -1), vec2(0, 1),
                                    vec2(-2, 0), vec2(2, 0), vec2(0, -2), vec2(0, 2),
                                    vec2(-3, 0), vec2(3, 0), vec2(0, -3), vec2(0, 3));
    for (int i = 0; i < 12; ++i)
    {
        vec2 shifted = p - shifts[i];
        if (any(lessThan(shifted, vec2(0.0))) || any(greaterThanEqual(shifted, vec2(size))))
            continue;
        float alpha = i < 4 ? effect.values.y : (i < 8 ? effect.values.z : effect.values.w);
        vec3 colour = colourBytes(texture(sourceColour, (0.5 + shifted * scale) / 64.0).rgb);
        acc += floor((colour - acc) * alpha);
    }
    return acc / 255.0;
}

void main()
{
    // Vulkan uses top-row-first images for both the picture and its depth.
    if (effect.mode == 1u) // Shifted reduction, preserving source alpha.
        outColour = texture(sourceColour, uv + effect.values.xy);
    else if (effect.mode == 2u) // Depth fog.
    {
        float depth = texelFetch(sourceDepth, ivec2(gl_FragCoord.xy), 0).r;
        float distance = depth >= 1.0 ? 1e30 : 0.1 / (1.0 - depth);
        float alpha = 0.0;
        for (uint i = 1u; i <= effect.count; ++i)
        {
            float threshold = effect.values.x + effect.values.y * float(i) / float(effect.count);
            if (distance < threshold)
                break;
            alpha = float((i * 128u) / effect.count) / 128.0;
        }
        outColour = vec4(texture(sourceColour, uv).rgb, alpha);
    }
    else if (effect.mode == 3u) // Depth of field.
    {
        float depth = texelFetch(sourceDepth, ivec2(gl_FragCoord.xy), 0).r;
        float z = depth >= 1.0 ? 0.0 : effect.values.x + effect.values.y * (1.0 - depth) / 0.1;
        float keep = 1.0;
        uint alphaStep = 128u / effect.count;
        for (uint i = 0u; i < effect.count && z <= float(effect.focusZ >> min(i, 31u)); ++i)
            keep *= 1.0 - float(alphaStep * (i + 1u)) / 128.0;
        outColour = vec4(texture(sourceColour, uv).rgb, 1.0 - keep);
    }
    else if (effect.mode == 4u) // Tint cutscene glow and scale its alpha.
        outColour = clamp(texture(sourceColour, uv) * effect.values, 0.0, 1.0);
    else if (effect.mode == 5u) // Average bilinear samples across each DoF pixel's footprint.
    {
        int taps = int(effect.count);
        vec2 stepUV = effect.values.xy / float(taps);
        vec3 colour = vec3(0.0);
        for (int y = 0; y < taps; ++y)
            for (int x = 0; x < taps; ++x)
            {
                vec2 offset = (vec2(x, y) + 0.5) * stepUV - 0.5 * effect.values.xy;
                colour += texture(sourceColour, uv + offset).rgb;
            }
        outColour = vec4(colour / float(taps * taps), 1.0);
    }
    else if (effect.mode == 6u) // Legacy bloom mask.
        outColour = vec4(effect.colour.rgb * reduceBloomMask(), 1.0);
    else if (effect.mode == 7u) // Separable legacy bloom blur.
    {
        vec2 d = effect.values.xy;
        vec4 colour = texture(sourceColour, uv) * 0.30;
        colour += (texture(sourceColour, uv + d) + texture(sourceColour, uv - d)) * 0.235;
        colour += (texture(sourceColour, uv + d * 2.0) + texture(sourceColour, uv - d * 2.0)) * 0.12;
        colour += (texture(sourceColour, uv + d * 3.0) + texture(sourceColour, uv - d * 3.0)) * 0.05;
        outColour = colour;
    }
    else if (effect.mode == 8u) // Legacy history uses UNORM rounding after mixing.
        outColour = mix(texture(historyColour, uv), texture(sourceColour, uv), effect.values.x);
    else if (effect.mode == 9u)
        outColour = vec4(texture(sourceColour, uv).rgb * effect.colour.rgb * effect.colour.a, 1.0);
    else if (effect.mode == 10u) // GS bloom mask.
        outColour = vec4(effect.colour.rgb * reduceGsBloomMask(), 1.0);
    else if (effect.mode == 11u) // GS history lerp truncates its delta to bytes.
    {
        vec3 current = colourBytes(texture(sourceColour, uv).rgb);
        vec3 previous = colourBytes(texture(historyColour, uv).rgb);
        outColour = vec4((current + floor((previous - current) * effect.values.x)) / 255.0, 1.0);
    }
    else if (effect.mode == 12u)
        outColour = vec4(gsBloomBlur(), 1.0);
    else if (effect.mode == 13u) // GS composite uses its original sprite texel centers.
    {
        vec2 pixel = gl_FragCoord.xy / effect.values.xy - 0.5;
        vec2 at = (0.5 + pixel * vec2(256.0 / 512.0, 256.0 / 448.0)) / 256.0;
        outColour = vec4(texture(sourceColour, at).rgb * effect.colour.rgb * effect.colour.a, 1.0);
    }
    else if (effect.mode == 15u) // Extract nonzero stencil pixels into a mask.
        outColour = vec4(1.0);
    else if (effect.mode == 16u) // Hard shadow.
        outColour = vec4(0.0, 0.0, 0.0, effect.values.x);
    else if (effect.mode == 17u) // 4 x 4 average, grouped from the lower-left as in GL.
    {
        ivec2 size = textureSize(sourceColour, 0);
        ivec2 base = ivec2(vec2(uv.x, 1.0 - uv.y) * vec2(size)) & ~3;
        float sum = 0.0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
                ivec2 at = min(base + ivec2(x, y), size - 1);
                at.y = size.y - 1 - at.y;
                sum += texelFetch(sourceColour, at, 0).r;
            }
        outColour = vec4(vec3(sum / 16.0), 1.0);
    }
    else if (effect.mode == 18u) // Soft shadow.
        outColour = vec4(0.0, 0.0, 0.0, clamp(texture(sourceColour, uv).r * effect.values.x, 0.0, 1.0));
    else if (effect.mode == ScreenBlur)
        outColour = vec4(texture(sourceColour, uv).rgb, effect.colour.a);
    else
        outColour = vec4(texture(sourceColour, uv).rgb, 1.0);
}
