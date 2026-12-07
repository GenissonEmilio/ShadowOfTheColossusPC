const uint ScreenBlur = 14u;

layout(push_constant) uniform Effect
{
    vec4 values;
    vec4 colour;
    uint mode;
    uint count;
    uint focusZ;
} effect;
