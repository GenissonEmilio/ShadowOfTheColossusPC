// Match GeometryUniforms in native_geometry_layout.h.
const uint LightDiffuse = 1u;
const uint LightFresnel = 2u;
const uint AlphaCutout = 0u;
const uint AlphaDepthOnly = 2u;
const uint TextureReflection = 2u;
const uint TextureRefraction = 3u;
const uint TextureScreenCopy = 4u;
const uint TexturePrevious = 5u;

layout(std140, set = 1, binding = 0) uniform GeometryUniforms
{
    mat4 clip;
    mat4 directions;
    mat4 colours;
    vec4 material;
    vec4 fog;
    vec4 textureParams;
    vec4 debugColour;
    uvec4 state;
    uint alphaReference;
    uint paletteOffset;
    vec4 depthFog; // Start, width, steps, enabled.
    vec4 screenSize;
} draw;
