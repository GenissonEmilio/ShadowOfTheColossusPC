#version 450
#extension GL_GOOGLE_include_directive : require

#include "geometry_uniforms.glsl"

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec4 colour;
layout(location = 3) in vec2 uv;

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColour;
layout(location = 2) out float outDepth;
layout(location = 3) noperspective out float outFog;

void main()
{
    vec4 clip = draw.clip * vec4(position, 1.0);
    // With a positive-height Vulkan viewport, invert desktop clip Y. Z is
    // in [0, W], so Z/W matches GL window depth (1 - 0.1 / W).
    gl_Position = vec4(clip.x, -clip.y, clip.w - 0.1, clip.w);
    outDepth = clip.w;
    outUv = uv + draw.material.yz;
    // The input bytes use a UNORM format. In GS modulation, 0x80 is 1.0.
    outColour = colour * (255.0 / 128.0);
    outColour.a *= draw.material.x;

    uint lightMode = draw.state.y;
    if (lightMode == LightFresnel)
    {
        vec3 cameraPosition = (draw.directions * vec4(position, 1.0)).xyz;
        float distanceToCamera = length(cameraPosition);
        if (distanceToCamera > 0.0)
        {
            float incidence = dot(cameraPosition / distanceToCamera, draw.directions[1].xyz);
            outColour.a *= 0.2 + 0.8 * (1.0 - abs(incidence));
        }
    }
    else if (lightMode == LightDiffuse)
    {
        vec3 light = max((draw.directions * vec4(normal, 1.0)).xyz, vec3(0.0));
        vec3 shade = (draw.colours * vec4(light, 1.0)).rgb;
        outColour.rgb = min(outColour.rgb * shade, vec3(255.0 / 128.0));
    }

    // The GS interpolates its vertex fog linearly in screen space.
    outFog = draw.state.z == 0u ? 1.0
        : clamp(draw.fog.w + draw.textureParams.w / max(clip.w, 0.001), 0.0, 255.0) / 255.0;
}
