#version 450
#extension GL_GOOGLE_include_directive : require

#include "geometry_uniforms.glsl"

layout(location = 0) in vec3 position;

void main()
{
    vec4 clip = draw.clip * vec4(position, 1.0);
    gl_Position = vec4(clip.x, -clip.y, clip.w - 0.1, clip.w);
}
