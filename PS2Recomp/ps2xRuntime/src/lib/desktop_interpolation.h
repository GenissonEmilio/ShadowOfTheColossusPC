#pragma once

// Frame generation between two real frames, at any point in between.
// 1. luma:    both frames at a quarter of the size (r: previous, g: current)
// 2. coarse:  a wide block search on it, one vector for 32 x 32 source pixels
// 3. motion:  refined on the full frames, one vector for 16 x 16 pixels
// 4. resolve: both frames warped along the motion to `phase` (0..1)
// The first three run once for a pair; the last one for each generated frame.
// Vectors are source pixels from the previous frame to the current one, stored
// as offset / 128 + 0.5. Passes are drawn into framebuffers, whose rows run
// from the bottom: they are read back with v flipped.
inline constexpr char kFrameLumaFragment[] = R"GLSL(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform sampler2D previousFrame;
uniform vec2 sourceSize;

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

void main()
{
    float before = 0.0, after = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
        {
            vec2 uv = fragTexCoord + (vec2(x, y) * 2.0 - 1.0) / sourceSize;
            before += luma(texture(previousFrame, uv).rgb);
            after += luma(texture(texture0, uv).rgb);
        }
    finalColor = vec4(before * 0.25, after * 0.25, 0.0, 1.0);
}
)GLSL";

inline constexpr char kFrameCoarseFragment[] = R"GLSL(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform vec2 sourceSize;

vec2 at(vec2 uv) { return texture(texture0, vec2(uv.x, 1.0 - uv.y)).rg; }

float before[16];

float cost(vec2 offset)
{
    float error = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        vec2 tap = (vec2(i % 4, i / 4) - 1.5) * 8.0;
        error += abs(before[i] - at(fragTexCoord + (tap + offset) / sourceSize).g);
    }
    // Of equal matches (flat areas, repeated patterns) take the shortest.
    return error / 16.0 + 0.0001 * length(offset);
}

void main()
{
    for (int i = 0; i < 16; ++i)
        before[i] = at(fragTexCoord + (vec2(i % 4, i / 4) - 1.5) * 8.0 / sourceSize).r;
    vec2 bestOffset = vec2(0.0);
    float still = cost(vec2(0.0));
    float best = still;
    if (still > 0.004)
    {
        for (int y = -7; y <= 7; ++y)
            for (int x = -7; x <= 7; ++x)
            {
                vec2 offset = vec2(x, y) * 8.0;
                float candidate = cost(offset);
                if (candidate < best) { best = candidate; bestOffset = offset; }
            }
        vec2 center = bestOffset;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                vec2 offset = center + vec2(x, y) * 4.0;
                float candidate = cost(offset);
                if (candidate < best) { best = candidate; bestOffset = offset; }
            }
    }
    finalColor = vec4(bestOffset / 128.0 + 0.5, 0.0, 1.0);
}
)GLSL";

inline constexpr char kFrameMotionFragment[] = R"GLSL(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform sampler2D previousFrame;
uniform sampler2D coarseField;
uniform vec2 sourceSize;

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

float before[9];

float cost(vec2 offset)
{
    float error = 0.0;
    for (int i = 0; i < 9; ++i)
    {
        vec2 tap = (vec2(i % 3, i / 3) - 1.0) * 5.0;
        error += abs(before[i] - luma(texture(texture0, fragTexCoord + (tap + offset) / sourceSize).rgb));
    }
    return error / 9.0 + 0.0001 * length(offset);
}

void main()
{
    for (int i = 0; i < 9; ++i)
        before[i] = luma(texture(previousFrame, fragTexCoord + (vec2(i % 3, i / 3) - 1.0) * 5.0 / sourceSize).rgb);
    vec2 bestOffset = vec2(0.0);
    float best = cost(vec2(0.0));
    if (best > 0.004)
    {
        ivec2 cells = textureSize(coarseField, 0);
        ivec2 cell = ivec2(vec2(fragTexCoord.x, 1.0 - fragTexCoord.y) * vec2(cells));
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                ivec2 near = clamp(cell + ivec2(x, y), ivec2(0), cells - 1);
                vec2 offset = floor((texelFetch(coarseField, near, 0).rg - 0.5) * 128.0 + 0.5);
                float candidate = cost(offset);
                if (candidate < best) { best = candidate; bestOffset = offset; }
                // Slow motion next to something fast, which the wide search missed.
                offset = vec2(x, y) * 4.0;
                candidate = cost(offset);
                if (candidate < best) { best = candidate; bestOffset = offset; }
            }
        for (float reach = 2.0; reach > 0.4; reach *= 0.5)
        {
            vec2 center = bestOffset;
            for (int y = -1; y <= 1; ++y)
                for (int x = -1; x <= 1; ++x)
                {
                    vec2 offset = center + vec2(x, y) * reach;
                    float candidate = cost(offset);
                    if (candidate < best) { best = candidate; bestOffset = offset; }
                }
        }
    }
    finalColor = vec4(clamp(bestOffset, -64.0, 63.0) / 128.0 + 0.5, 1.0 - smoothstep(0.04, 0.10, best), 1.0);
}
)GLSL";

inline constexpr char kFrameResolveFragment[] = R"GLSL(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform sampler2D previousFrame;
uniform sampler2D motionField;
uniform vec2 sourceSize;
uniform float phase;

float difference(vec3 a, vec3 b)
{
    vec3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

float mismatch(vec2 left, vec2 right)
{
    float error = difference(texture(previousFrame, left).rgb, texture(texture0, right).rgb) * 2.0;
    for (int i = 0; i < 4; ++i)
    {
        vec2 tap = (vec2(i % 2, i / 2) * 2.0 - 1.0) * 3.0 / sourceSize;
        error += difference(texture(previousFrame, left + tap).rgb, texture(texture0, right + tap).rgb);
    }
    return error / 6.0;
}

bool inside(vec2 uv) { return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))); }

void main()
{
    vec2 uv = fragTexCoord;
    vec3 after = texture(texture0, uv).rgb;
    vec3 before = texture(previousFrame, uv).rgb;
    // Pixels that do not change (the game's own HUD, still scenery) stay exact.
    float best = mismatch(uv, uv);
    if (best < 0.008)
    {
        finalColor = vec4(after, 1.0);
        return;
    }
    // Of the four blocks around, take for each pixel the motion under which
    // both frames agree: edges then follow the object, not the block.
    ivec2 cells = textureSize(motionField, 0);
    ivec2 corner = ivec2(floor(vec2(uv.x, 1.0 - uv.y) * vec2(cells) - 0.5));
    vec2 motion = vec2(0.0);
    float confidence = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        vec3 cell = texelFetch(motionField, clamp(corner + ivec2(i % 2, i / 2), ivec2(0), cells - 1), 0).rgb;
        confidence = max(confidence, cell.b);
        vec2 offset = floor((cell.rg - 0.5) * 256.0 + 0.5) * 0.5 / sourceSize;
        float candidate = mismatch(uv - offset * phase, uv + offset * (1.0 - phase));
        if (candidate < best) { best = candidate; motion = offset; }
    }
    vec2 left = uv - motion * phase, right = uv + motion * (1.0 - phase);
    vec3 a = texture(previousFrame, left).rgb;
    vec3 b = texture(texture0, right).rgb;
    vec3 warped = !inside(left) ? b : !inside(right) ? a : mix(a, b, phase);
    // Nothing matched around here (a cut to another scene): a real picture.
    finalColor = vec4(mix(phase < 0.5 ? before : after, warped, confidence), 1.0);
}
)GLSL";
