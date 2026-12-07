#version 450
#extension GL_GOOGLE_include_directive : require

#include "effects_push.glsl"

layout(location = 0) out vec2 uv;

void main()
{
    if (effect.mode == ScreenBlur)
    {
        // Keep the transformed copy bounded by its four actual corners.
        const vec2 corners[6] = vec2[6](vec2(0, 1), vec2(1, 1), vec2(0, 0),
                                        vec2(1, 1), vec2(1, 0), vec2(0, 0));
        uv = corners[gl_VertexIndex];
        vec2 p = uv * 2.0 - 1.0;
        if (effect.values.x != 0.0)
        {
            p *= effect.values.x;
            float s = sin(effect.values.y), c = cos(effect.values.y);
            p = vec2(p.x * c - p.y * s, p.x * s + p.y * c) + effect.values.zw;
        }
        gl_Position = vec4(p, 0.0, 1.0);
    }
    else
    {
        uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
        gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
    }
}
