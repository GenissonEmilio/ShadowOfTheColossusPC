#version 450
#extension GL_GOOGLE_include_directive : require

#include "geometry_uniforms.glsl"

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec4 colour;
layout(location = 3) in vec2 uv;
#ifdef GPU_SKINNING
layout(location = 4) in vec3 bones;
layout(location = 5) in vec3 weights;
layout(std430, set = 1, binding = 2) readonly buffer SkinPalettes
{
    vec4 columns[];
} skin;
#endif

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColour;
layout(location = 2) out float outDepth;
layout(location = 3) out float outFogTimesW;

void main()
{
    vec3 posedPosition = position;
    vec3 posedNormal = normal;
#ifdef GPU_SKINNING
    posedPosition = vec3(0.0);
    posedNormal = vec3(0.0);
    for (int influence = 0; influence < 3; ++influence)
    {
        float weight = weights[influence];
        if (weight != 0.0)
        {
            uint base = draw.paletteOffset + uint(bones[influence] + 0.5);
            mat3 basis = mat3(skin.columns[base].xyz, skin.columns[base + 1u].xyz, skin.columns[base + 2u].xyz);
            posedPosition += weight * (basis * position + skin.columns[base + 3u].xyz);
            posedNormal += weight * (basis * normal);
        }
    }
#endif
    vec4 clip = draw.clip * vec4(posedPosition, 1.0);
    // With a positive-height Vulkan viewport, invert desktop clip Y. Z is
    // in [0, W], so Z/W matches GL window depth (1 - clipNear / W).
    gl_Position = vec4(clip.x, -clip.y, clip.w - draw.screenSize.z, clip.w);
    outDepth = clip.w;
    outUv = uv + draw.material.yz;
    // The input bytes use a UNORM format. In GS modulation, 0x80 is 1.0.
    outColour = colour * (255.0 / 128.0);
    outColour.a *= draw.material.x;

    uint lightMode = draw.state.y;
    if (lightMode == LightFresnel)
    {
        vec3 cameraPosition = (draw.directions * vec4(posedPosition, 1.0)).xyz;
        float distanceToCamera = length(cameraPosition);
        if (distanceToCamera > 0.0)
        {
            float incidence = dot(cameraPosition / distanceToCamera, draw.directions[1].xyz);
            outColour.a *= 0.2 + 0.8 * (1.0 - abs(incidence));
        }
    }
    else if (lightMode == LightDiffuse)
    {
        vec3 light = max((draw.directions * vec4(posedNormal, 1.0)).xyz, vec3(0.0));
        vec3 shade = (draw.colours * vec4(light, 1.0)).rgb;
        outColour.rgb = min(outColour.rgb * shade, vec3(255.0 / 128.0));
    }

    // Keep the fog numerator in clip space so triangles crossing W=0 can
    // be clipped before the fragment shader recovers screen-linear fog.
    outFogTimesW = draw.state.z == 0u ? 0.0
        : clamp(draw.fog.w + draw.textureParams.w / max(clip.w, 0.001), 0.0, 255.0) / 255.0 * clip.w;
}
