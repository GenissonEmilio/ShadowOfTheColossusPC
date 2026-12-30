// Native renderer on OpenGL (see runtime/native_renderer.h and the Metal
// backend, which this follows pass for pass): GL 3.3 core with GLSL on
// macOS (SOTC_NATIVE_GL=1, to check it against Metal), vitaGL with CG on the
// Vita. Render targets are GL textures, so the picture is y-up: screen
// positions come from the clip position (no gl_FragCoord), and the output is
// flipped once when it is read back.
//
// The GL work runs on a render thread of its own (GlBackend at the end): the
// game thread records a frame while the one before is drawn and shown.
//
// Vita (vitaGL) differences: CG shaders; every framebuffer gets its own depth
// and stencil (nothing to attach); no depth textures, so the passes that read
// depth (bloom mask, depth of field) are left out there for now.
#include "native_backend.h"
#include "native_history_state.h"
#include "native_pal_solar_flare.h"
#include "runtime/native_tuning.h"

#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__) || (defined(__vita__) && defined(PS2X_VITA_SDL2_SHIM))

#if defined(__ANDROID__)
#include <EGL/egl.h>
#include "../android_performance_hint.h"
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <malloc.h>
#include <unistd.h>
#include "native_gl_memory_policy.h"
#include "runtime/ps2_android_runtime.h"
#elif defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>
#include <malloc/malloc.h>
#elif defined(_WIN32)
#include "external/glad.h" // the loader initialized by the desktop raylib window
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include "runtime/ps2_thread_load.h"
#elif defined(__linux__) && !defined(__ANDROID__)
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include <malloc.h>
#else
#include <mutex>
#include <malloc.h>
#include <vitaGL.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#define PS2X_NATIVE_VITA 1
std::recursive_mutex &ps2xVitaGlMutex();
extern "C" unsigned int _pthread_stack_default_user; // ps2_vita_runtime.cpp
extern "C" unsigned int _newlib_heap_size_user;      // ps2_vita_runtime.cpp
#endif

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#define PS2X_NATIVE_GL_DESKTOP 1
#include "../desktop_frame_pacing.h"
#endif
// Kept meshes get vertex array objects of their own (Android: the driver's
// per-call cost dominated the render thread).
#if defined(__ANDROID__)
#define PS2X_GL_MESH_VAO 1
#else
#define PS2X_GL_MESH_VAO 0
#endif
// Kept plain meshes share large vertex buffers ("pages"), one vertex array
// each: changing mesh no longer rebinds the vertex layout (~1,300 binds a
// frame in SotC's shrine on Android).
#if PS2X_GL_MESH_VAO
#define PS2X_GL_MESH_POOL 1
#else
#define PS2X_GL_MESH_POOL 0
#endif
#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
#define PS2X_NATIVE_GL_SHARED 1
#include "shared_presentation_slot.h"
#endif

#include "ThreadNaming.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    constexpr float kNearW = 0.1f;
#if defined(PS2X_NATIVE_GL_DESKTOP)
    using native_renderer::detail::PalSolarFlare;
    thread_local const PalSolarFlare *stagedPalSolarFlare = nullptr;

    const char *kSolarVertex = R"(layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
uniform int uPass;
uniform vec2 uSize;
uniform vec4 uRect, uUV;
out vec2 vUV;
out vec4 vColor;
void main()
{
    vec2 t = aPos * 0.5 + 0.5;
    vec2 xy = uPass == 0 ? aPos : uRect.xy + t * uRect.zw;
    // The GS samples integer position coordinates.
    gl_Position = vec4(((xy + 0.5) / uSize * 2.0 - 1.0) * vec2(1.0, -1.0), 0.0, 1.0);
    vUV = uUV.xy + t * uUV.zw;
    vColor = aColor;
}
)";

    const char *kSolarFragment = R"(uniform sampler2D uSrc, uDepth;
uniform int uPass;
uniform vec2 uSize;
uniform vec4 uTint;
uniform vec3 uZ;
uniform float uScale;
in vec2 vUV;
in vec4 vColor;
out vec4 oColor;
void main()
{
    if (uPass == 0)
    {
        ivec2 size = textureSize(uDepth, 0);
        ivec2 pixel = min(ivec2(gl_FragCoord.xy / uSize * vec2(size)), size - 1);
        float d = texelFetch(uDepth, pixel, 0).r;
        float sceneZ = d >= 1.0 ? 0.0 : uZ.y + uZ.z * (1.0 - d) / 0.1;
        if (sceneZ > uZ.x + 0.5)
            discard;
        vec4 shade = floor(vColor * 255.0 + 0.001);
        oColor = vec4(floor(shade.rgb * shade.a / 128.0), shade.a) / 255.0;
        return;
    }
    vec2 size = vec2(textureSize(uSrc, 0));
    vec2 uv = vUV;
    if (uPass == 4) // four zoom sprites, region clamp to texels 2 through 61
        uv = clamp(uv, vec2(2.5), size - 2.5);
    vec4 texel = floor(texture(uSrc, vec2(uv.x, size.y - uv.y) / size) * 255.0 + 0.001);
    if (uPass >= 3) // PSMCT24 uses TEXA's alpha
        texel.a = 128.0;
    vec4 col = min(floor(texel * uTint), 255.0);
    if (uPass >= 2) // ALPHA_1 = 0x48: Add (Cs x As)
        col.rgb = floor(col.rgb * col.a / 128.0) * uScale;
    oColor = col / 255.0;
}
)";
#endif
#if !defined(PS2X_NATIVE_VITA)
    bool alphaBatching()
    {
        static const bool enabled = [] {
            const char *value = std::getenv("SOTC_GL_ALPHA_BATCH");
            return !value || std::strcmp(value, "0") != 0;
        }();
        return enabled;
    }

    // Phones: an alpha-tested mesh under the normal blend is drawn as one
    // depth pass and one colour pass, as opaque ones already are, instead of
    // per-triangle ranges. Exact where passing texels are opaque (the
    // foliage's 0x80); where a later passing texel is translucent and in front
    // of an earlier triangle of the same mesh, that earlier triangle is hidden
    // there instead of showing through. SOTC_GL_ALPHA_FAST=0 keeps the exact
    // order (=1 turns it on elsewhere).
    bool alphaFastOrder()
    {
        static const bool enabled = [] {
            const char *value = std::getenv("SOTC_GL_ALPHA_FAST");
#if defined(__ANDROID__)
            return !value || std::strcmp(value, "0") != 0;
#else
            return value && std::strcmp(value, "1") == 0;
#endif
        }();
        return enabled;
    }

    using AlphaPosition = std::array<float, 3>;

    struct AlphaSkinPosition
    {
        AlphaPosition position;
        float bone[3], weight[3];
    };
#endif
#if defined(__ANDROID__)
    // GL_EXT_depth_clamp and GL_NV_depth_clamp use the same enum value.
    constexpr GLenum kGlesDepthClamp = 0x864F;
#endif

    // The host heap in use (the Vita's newlib heap, 160 MB; the Mac's malloc
    // zones): the memory log and the eviction under pressure read it.
    uint64_t heapUsed()
    {
#if defined(PS2X_NATIVE_VITA) || defined(__ANDROID__)
        return mallinfo().uordblks;
#elif defined(__linux__)
        return mallinfo2().uordblks;
#elif defined(_WIN32)
        return 0; // no portable measurement of bytes allocated by the CRT heap
#else
        malloc_statistics_t stats{};
        malloc_zone_statistics(nullptr, &stats);
        return stats.size_in_use;
#endif
    }

    // vitaGL puts what does not fit its GPU pools (CDRAM, then its share of
    // main RAM) into the newlib heap (use_extra_mem): textures there are
    // counted apart. False elsewhere.
    bool inHostHeap(const void *p)
    {
#if defined(PS2X_NATIVE_VITA)
        static uintptr_t base = 0, end = 0;
        if (!base)
        {
            void *probe = std::malloc(16);
            SceKernelMemBlockInfo info{};
            info.size = sizeof(info);
            if (probe && sceKernelGetMemBlockInfoByAddr(probe, &info) >= 0)
            {
                base = reinterpret_cast<uintptr_t>(info.mappedBase);
                end = base + info.mappedSize;
            }
            std::free(probe);
        }
        const uintptr_t a = reinterpret_cast<uintptr_t>(p);
        return a >= base && a < end;
#else
        (void)p;
        return false;
#endif
    }

#if !defined(PS2X_NATIVE_VITA)
    float queryMaxAnisotropy()
    {
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        bool supported = major > 4 || (major == 4 && minor >= 6);
        if (!supported)
        {
            GLint count = 0;
            glGetIntegerv(GL_NUM_EXTENSIONS, &count);
            for (GLint i = 0; i < count && !supported; ++i)
            {
                const auto *extension = reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i));
                supported = extension && (std::strcmp(extension, "GL_EXT_texture_filter_anisotropic") == 0 ||
                                          std::strcmp(extension, "GL_ARB_texture_filter_anisotropic") == 0);
            }
        }
        GLfloat limit = 1.0f;
        if (supported)
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &limit);
        return limit;
    }

    const char *kMainVertex = R"(layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec2 aUV;
uniform vec4 uClip[4], uDirections[4], uColours[4]; // matrix columns
uniform vec4 uMisc;  // lit, opacity, uv offset
uniform vec4 uFogB;  // clip near, fog per pixel, vertex fog, base
uniform vec4 uFogC;  // scale, lod K, lod scale, max lod
#ifdef GL_ES
uniform bool uClampShadowDepth;
#endif
out vec4 vUV;        // uv, w, fog x w (the fog factor is linear on the screen, as the GS's)
out vec4 vColor;
out vec4 vScreen;    // clip x, y, w
void main()
{
    vec4 c = uClip[0] * aPos.x + uClip[1] * aPos.y + uClip[2] * aPos.z + uClip[3];
    // Depth from w: window depth = 1 - clipNear / w.
    gl_Position = vec4(c.x, c.y, c.w - 2.0 * uFogB.x, c.w);
#ifdef GL_ES
    if (uClampShadowDepth && c.w > 0.0)
        gl_Position.z = max(gl_Position.z, -c.w);
#endif
    float fog = uFogB.z > 0.5 ? clamp(uFogB.w + uFogC.x / max(c.w, 1e-3), 0.0, 255.0) / 255.0 : 1.0;
    vUV = vec4(aUV + uMisc.zw, c.w, fog * c.w);
    vColor = aColor / 128.0;
    vColor.a *= uMisc.y;
    if (uMisc.x < -0.5) // water (microcode 1): alpha x (0.2 + 0.8 (1 - |n . v|)) in camera space
    {
        vec4 p = uDirections[0] * aPos.x + uDirections[1] * aPos.y + uDirections[2] * aPos.z + uDirections[3];
        float c = dot(normalize(p.xyz), uDirections[1].xyz);
        vColor.a *= 0.2 + 0.8 * (1.0 - abs(c));
    }
    else if (uMisc.x > 0.5)
    {
        vec4 d = max(uDirections[0] * aNormal.x + uDirections[1] * aNormal.y + uDirections[2] * aNormal.z + uDirections[3], 0.0);
        d.w = 1.0;
        vec4 light = uColours[0] * d.x + uColours[1] * d.y + uColours[2] * d.z + uColours[3];
        vColor.rgb = min(vColor.rgb * light.rgb, vec3(255.0 / 128.0));
    }
    vScreen = vec4(c.x, c.y, c.w, 0.0);
}
)";

    const char *kMainFragment = R"(in vec4 vUV;
in vec4 vColor;
in vec4 vScreen;
uniform sampler2D uTex, uBackground, uReflection, uRefraction;
uniform vec4 uFogA;      // start, width, steps, fogged
uniform vec4 uFogB;      // clip near, fog per pixel, vertex fog, base
uniform vec4 uFogC;      // scale, lod K, lod scale, max lod (-1: hardware footprint)
uniform vec4 uFogColour; // rgb, textured mode
uniform vec4 uDebug;
uniform vec4 uAlphaTest; // FB_ONLY enabled, GS byte reference, depth-only phase
out vec4 oColor;

float rippleOffset(float band, vec2 ripple)
{
    return (sin(2.0 * (12.0 * band + ripple.x) * 75.39822 / ripple.y) + 1.0)
         * (6.4 * band / ripple.y + 0.2) / 256.0;
}

vec3 sampleMirror(vec2 uv, vec2 ripple)
{
    if (ripple.y <= 0.0)
        return textureLod(uReflection, uv, 0.0).rgb;

    // The GS shifts eight-row strips in its 256-row copy, then samples
    // that copy linearly. Interpolate the shifted colors across a strip seam.
    float row = clamp((1.0 - uv.y) * 256.0 - 0.5, 0.0, 255.0);
    float upperRow = floor(row);
    float band = floor(upperRow / 8.0);
    float nextBand = floor(min(upperRow + 1.0, 255.0) / 8.0);
    float x = uv.x + rippleOffset(band, ripple);
    if (band == nextBand)
        return textureLod(uReflection, vec2(x, uv.y), 0.0).rgb;
    vec3 upper = textureLod(uReflection, vec2(x, 1.0 - (upperRow + 0.5) / 256.0), 0.0).rgb;
    vec3 lower = textureLod(uReflection, vec2(uv.x + rippleOffset(nextBand, ripple),
                                            1.0 - (upperRow + 1.5) / 256.0), 0.0).rgb;
    return mix(upper, lower, row - upperRow);
}

void main()
{
    float textured = uFogColour.w;
    vec2 screen = vScreen.xy / vScreen.z * 0.5 + 0.5;
    float depth = vUV.z;
    // Textured 5 and 4 sample pictures this renderer drew (y-up in GL) at
    // the draw's PS2 UV (v down the screen): v is turned over.
    if (textured > 4.5) // the last frame shown, at the draw's UV
    {
        oColor = vec4(texture(uTex, vec2(vUV.x, 1.0 - vUV.y)).rgb, 1.0) * vColor;
        return;
    }
    if (textured > 3.5)
    {
        vec4 c = vec4(texture(uRefraction, vec2(vUV.x, 1.0 - vUV.y)).rgb, 1.0) * vColor;
        if (c.a < 0.02)
            discard;
        oColor = c;
        return;
    }
    if (textured > 2.5)
    {
        oColor = vec4(clamp(texture(uRefraction, screen).rgb * uDebug.rgb, 0.0, 1.0), -uDebug.w);
        return;
    }
    if (textured > 1.5)
    {
        // TEX0 TCC 0: the mirror's alpha is not read; the vertex alpha (microcode 1) x VU 0x3f3 w.
        vec3 mirror = sampleMirror(screen, uFogC.yz);
        oColor = vec4(clamp(mirror * uDebug.rgb * vColor.rgb, 0.0, 1.0), clamp(vColor.a * -uDebug.w, 0.0, 1.0));
        return;
    }
    float lod = uFogC.w > 0.0 ? clamp(log2(max(depth, 1e-3)) * uFogC.z + uFogC.y, 0.0, uFogC.w) : 0.0;
    vec4 t = vec4(vec3(128.0 / 255.0), 1.0); // GS untextured RGB uses vertex / 255
    if (textured > 0.5)
        t = uFogC.w < 0.0 ? texture(uTex, vUV.xy) : textureLod(uTex, vUV.xy, lod);
    float alpha = clamp(t.a * (textured > 0.5 ? 2.0 : 1.0) * vColor.a, 0.0, 1.0);
    // Alpha TEST precedes the GS's blend-alpha saturation at 0x80. AFAIL
    // FB_ONLY keeps even a low-alpha colour fragment, but not its Z.
    float gsAlpha = clamp((textured > 0.5 ? t.a * 255.0 : 128.0) * vColor.a, 0.0, 255.0);
    if (uAlphaTest.x > 0.5 && uAlphaTest.z > 0.5)
    {
        if (gsAlpha < uAlphaTest.y)
            discard;
#ifdef GL_ES
        // This pass has all colour writes masked. It only updates depth.
        oColor = vec4(0.0);
        return;
#endif
    }
    if (uAlphaTest.x < 0.5 && alpha < 0.02)
        discard;
    if (uDebug.w > 0.0)
    {
        oColor = vec4(uDebug.rgb, 1.0);
        return;
    }
    vec3 rgb = clamp(t.rgb * vColor.rgb, 0.0, 1.0);
    // The GS spreads the clamped vertex fog linearly across the screen. Large
    // walls and ceilings that cross the fog's range then show creases
    // along their triangle edges; per pixel the same curve stays smooth.
    float fog = vUV.w / vUV.z;
    if (uFogB.z > 0.5 && uFogB.y > 0.5)
        fog = clamp(uFogB.w + uFogC.x / max(vUV.z, 1e-3), 0.0, 255.0) / 255.0;
    rgb = mix(uFogColour.rgb, rgb, fog);
    if (uFogA.w > 0.5)
    {
        float f = clamp((depth - uFogA.x) / uFogA.y, 0.0, 1.0);
        if (uFogA.z > 0.0)
            f = floor(f * uFogA.z) / uFogA.z;
        rgb = mix(rgb, texture(uBackground, screen).rgb, f);
    }
    oColor = vec4(rgb, alpha);
}
)";

#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
    const char *kShadowVolumeVertex = R"(layout(location = 0) in vec3 aPos;
uniform vec4 uClip[4];
void main()
{
    vec4 c = uClip[0] * aPos.x + uClip[1] * aPos.y + uClip[2] * aPos.z + uClip[3];
    gl_Position = vec4(c.x, c.y, c.w - 0.2, c.w);
#ifdef CLAMP_DEPTH
    if (c.w > 0.0) // no depth clamp in this driver
        gl_Position.z = max(gl_Position.z, -c.w);
#endif
}
)";
    // CPU-expanded volume vertices have alpha 0x80. The general shader
    // would discard none, and all colour channels are masked on this pass.
    const char *kShadowVolumeFragment = "void main() {}";
#endif

    // Full-screen passes: a triangle over the screen, uv 0..1 (y up).
    const char *kQuadVertex = R"(layout(location = 0) in vec2 aPos;
uniform vec4 uQuad; // blur copy: scale, angle, offset (NDC); scale 0: plain
out vec2 vUV;
void main()
{
    vec2 p = aPos;
    if (uQuad.x != 0.0)
    {
        vec2 c = aPos * uQuad.x;
        float s = sin(uQuad.y), k = cos(uQuad.y);
        p = vec2(c.x * k - c.y * s, c.x * s + c.y * k) + uQuad.zw;
    }
    gl_Position = vec4(p, 0.0, 1.0);
    vUV = aPos * 0.5 + 0.5;
}
)";

    const char *kQuadFragment = R"(in vec2 vUV;
uniform sampler2D uSrc, uSrc2, uDepth;
uniform int uMode;
uniform vec4 uA, uB, uC;
out vec4 oColor;
float gsZ(float d, float zA, float zB) { return d >= 1.0 ? 0.0 : zA + zB * (1.0 - d) / 0.1; }
void main()
{
    if (uMode == 0) // copy
        oColor = vec4(texture(uSrc, vUV).rgb, 1.0);
    else if (uMode == 1) // blur: uA.xy step
    {
        float w0 = 0.30, w1 = 0.235, w2 = 0.12, w3 = 0.05;
        vec4 c = texture(uSrc, vUV) * w0;
        c += (texture(uSrc, vUV + uA.xy) + texture(uSrc, vUV - uA.xy)) * w1;
        c += (texture(uSrc, vUV + uA.xy * 2.0) + texture(uSrc, vUV - uA.xy * 2.0)) * w2;
        c += (texture(uSrc, vUV + uA.xy * 3.0) + texture(uSrc, vUV - uA.xy * 3.0)) * w3;
        oColor = c;
    }
    else if (uMode == 2) // temporal: mix(previous, current, uA.x)
        oColor = mix(texture(uSrc2, vUV), texture(uSrc, vUV), uA.x);
    else if (uMode == 3) // blur copy: alpha uA.x
        oColor = vec4(texture(uSrc, vUV).rgb, uA.x);
    else if (uMode == 4) // tint: rgb x uA.rgb, alpha uA.a
        oColor = vec4(clamp(texture(uSrc, vUV).rgb * uA.rgb, 0.0, 1.0), uA.a);
    else if (uMode == 13) // plain copy, alpha kept, shifted by uA.xy
        oColor = texture(uSrc, vUV + uA.xy);
    else if (uMode == 14) // glow: rgb x uA.rgb, alpha x uA.a
    {
        vec4 c = texture(uSrc, vUV);
        oColor = clamp(vec4(c.rgb * uA.rgb, c.a * uA.a), 0.0, 1.0);
    }
    else if (uMode == 5) // shadow darken: alpha uA.x
        oColor = vec4(0.0, 0.0, 0.0, uA.x);
    else if (uMode == 6) // shadow mask write
        oColor = vec4(1.0);
    else if (uMode == 7 || uMode == 8) // 4 x 4 reduction: shadow mask (7) or bloom mask from depth (8)
    {
        vec2 size = uMode == 7 ? vec2(textureSize(uSrc, 0)) : vec2(textureSize(uDepth, 0));
        ivec2 base = ivec2(vUV * size) & ~3;
        float sum = 0.0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
                ivec2 at = min(base + ivec2(x, y), ivec2(size) - 1);
                if (uMode == 7)
                    sum += texelFetch(uSrc, at, 0).r;
                else
                    sum += gsZ(texelFetch(uDepth, at, 0).r, uA.y, uA.z) <= uA.x + 1.0 ? 1.0 : 0.0;
            }
        oColor = uMode == 7 ? vec4(vec3(sum / 16.0), 1.0) : vec4(uB.rgb * (sum / 16.0), 1.0);
    }
    else if (uMode == 9) // soft shadow: alpha mask x uA.x
        oColor = vec4(0.0, 0.0, 0.0, clamp(texture(uSrc, vUV).r * uA.x, 0.0, 1.0));
    else if (uMode == 10) // bloom composite: rgb x uB.rgb x uB.a
        oColor = vec4(texture(uSrc, vUV).rgb * uB.rgb * uB.a, 1.0);
    else if (uMode == 15) // the GS chain's mask at 256 x 256 (rows from the top): bilinear over the PS2 frame's
    {                     // texels (p + 0.5) x (2, 1.75), each white where GS Z <= uA.x + 1; uB the mask colour
        vec2 size = vec2(textureSize(uDepth, 0));
        vec2 p = vec2(floor(gl_FragCoord.x), 255.0 - floor(gl_FragCoord.y));
        vec2 t = (p + 0.5) * vec2(2.0, 1.75) - 0.5;
        vec2 i0 = floor(t), f = t - i0;
        float m[4];
        for (int k = 0; k < 4; ++k)
        {
            vec2 at = clamp(i0 + vec2(k & 1, k >> 1), vec2(0.0), vec2(511.0, 447.0));
            vec2 px = (at + 0.5) * size / vec2(512.0, 448.0);
            ivec2 ip = ivec2(min(px.x, size.x - 1.0), min(size.y - 1.0 - px.y, size.y - 1.0));
            m[k] = gsZ(texelFetch(uDepth, max(ip, ivec2(0)), 0).r, uA.y, uA.z) <= uA.x + 1.0 ? 1.0 : 0.0;
        }
        oColor = vec4(uB.rgb * mix(mix(m[0], m[1], f.x), mix(m[2], m[3], f.x), f.y), 1.0);
    }
    else if (uMode == 16) // the GS chain's blur: the 64 x 64 source onto uA.x pixels, 12 shifted lerps (8-bit, truncated)
    {
        // Worked with rows from the top as the GS's: the lerps weigh the later
        // taps more, so the glow drifts (down and right) as the game's does.
        float r = uA.x, k = 64.0 / r;
        vec2 p = vec2(floor(gl_FragCoord.x), r - 1.0 - floor(gl_FragCoord.y));
        vec2 t0 = (p + 0.5) * k;
        vec3 acc = floor(texture(uSrc, vec2(t0.x, 64.0 - t0.y) / 64.0).rgb * 255.0 + 0.001);
        vec2 d[12] = vec2[12](vec2(-1, 0), vec2(1, 0), vec2(0, -1), vec2(0, 1), vec2(-2, 0), vec2(2, 0),
                              vec2(0, -2), vec2(0, 2), vec2(-3, 0), vec2(3, 0), vec2(0, -3), vec2(0, 3));
        for (int i = 0; i < 12; ++i)
        {
            float a = i < 4 ? uA.y : (i < 8 ? uA.z : uA.w);
            vec2 q = p - d[i];
            if (any(lessThan(q, vec2(0.0))) || any(greaterThanEqual(q, vec2(r))))
                continue;
            vec2 t = 0.5 + q * k;
            vec3 c = floor(texture(uSrc, vec2(t.x, 64.0 - t.y) / 64.0).rgb * 255.0 + 0.001);
            acc += floor((c - acc) * a);
        }
        oColor = vec4(acc / 255.0, 1.0);
    }
    else if (uMode == 17) // the GS chain's temporal step: Cd + ((Cs - Cd) x uA.x) truncated, Cs the history (uSrc2)
    {
        vec3 cd = floor(texture(uSrc, vUV).rgb * 255.0 + 0.001), cs = floor(texture(uSrc2, vUV).rgb * 255.0 + 0.001);
        oColor = vec4((cd + floor((cs - cd) * uA.x)) / 255.0, 1.0);
    }
    else if (uMode == 18) // the GS chain's composite: UV 0.5..256.5 over the PS2 frame; uA.xy render pixels per PS2 pixel
    {
        vec2 size = vec2(textureSize(uDepth, 0));
        vec2 x = vec2(gl_FragCoord.x, size.y - gl_FragCoord.y) / uA.xy - 0.5;
        vec2 uv = (0.5 + x * vec2(256.0 / 512.0, 256.0 / 448.0)) / 256.0;
        oColor = vec4(texture(uSrc, vec2(uv.x, 1.0 - uv.y)).rgb * uB.rgb * uB.a, 1.0);
    }
#ifndef GL_ES
    else if (uMode == 19) // Average bilinear samples across each reduced pixel's footprint.
    {
        int taps = int(uA.z);
        vec2 stepUV = uA.xy / float(taps);
        vec3 rgb = vec3(0.0);
        for (int y = 0; y < taps; ++y)
            for (int x = 0; x < taps; ++x)
            {
                vec2 offset = (vec2(x, y) + 0.5) * stepUV - 0.5 * uA.xy;
                rgb += texture(uSrc, vUV + offset).rgb;
            }
        oColor = vec4(rgb / float(taps * taps), 1.0);
    }
#endif
    else if (uMode == 12) // zFog: background (uSrc) by the depth's slice; uA = start, width, steps
    {
        float d = texelFetch(uDepth, ivec2(vUV * vec2(textureSize(uDepth, 0))), 0).r;
        float w = d >= 1.0 ? 1e30 : 0.1 / (1.0 - d);
        int steps = int(uA.z);
        float a = 0.0;
        for (int i = 0; i <= steps; ++i)
            if (w >= uA.x + uA.y * float(i) / float(steps))
                a = float((i * 128) / steps) / 128.0;
        oColor = vec4(texture(uSrc, vUV).rgb, a);
    }
    else // 11: depth of field: uA = zA, zB, focusZ, slices
    {
        float d = texelFetch(uDepth, ivec2(vUV * vec2(textureSize(uDepth, 0))), 0).r;
        float z = gsZ(d, uA.x, uA.y);
        float keep = 1.0;
        int slices = int(uA.w);
        int alphaStep = 128 / slices;
        for (int i = 0; i < slices && z <= float(uint(uA.z) >> uint(i)); ++i)
            keep *= 1.0 - float(alphaStep * (i + 1)) / 128.0;
        oColor = vec4(texture(uSrc, vUV).rgb, 1.0 - keep);
    }
}
)";
#else
    // ---- CG (Vita): the same stages. Varyings are float4 (Vita3K pairs them by size). ----
    const char *kMainVertex = R"(
void main(float3 aPos, float3 aNormal, float4 aColor, float2 aUV,
          uniform float4 uClip[4], uniform float4 uDirections[4], uniform float4 uColours[4],
          uniform float4 uMisc, uniform float4 uFogB, uniform float4 uFogC,
          float4 out oPosition : POSITION,
          float4 out vUV : TEXCOORD0,
          float4 out vColor : TEXCOORD1,
          float4 out vScreen : TEXCOORD2)
{
    float4 c = uClip[0] * aPos.x + uClip[1] * aPos.y + uClip[2] * aPos.z + uClip[3];
    oPosition = float4(c.x, c.y, c.w - 2.0 * uFogB.x, c.w);
    float fog = uFogB.z > 0.5 ? clamp(uFogB.w + uFogC.x / max(c.w, 1e-3), 0.0, 255.0) / 255.0 : 1.0;
    vUV = float4(aUV + uMisc.zw, c.w, fog * c.w);
    vColor = aColor / 128.0;
    vColor.a *= uMisc.y;
    if (uMisc.x < -0.5) // water (microcode 1): alpha x (0.2 + 0.8 (1 - |n . v|)) in camera space
    {
        float4 p = uDirections[0] * aPos.x + uDirections[1] * aPos.y + uDirections[2] * aPos.z + uDirections[3];
        float c = dot(normalize(p.xyz), uDirections[1].xyz);
        vColor.a *= 0.2 + 0.8 * (1.0 - abs(c));
    }
    else if (uMisc.x > 0.5)
    {
        float4 d = max(uDirections[0] * aNormal.x + uDirections[1] * aNormal.y + uDirections[2] * aNormal.z + uDirections[3], 0.0);
        d.w = 1.0;
        float4 light = uColours[0] * d.x + uColours[1] * d.y + uColours[2] * d.z + uColours[3];
        vColor.rgb = min(vColor.rgb * light.rgb, float3(255.0 / 128.0, 255.0 / 128.0, 255.0 / 128.0));
    }
    vScreen = float4(c.x, c.y, c.w, 0.0);
}
)";

    const char *kMainFragment = R"(
float4 main(float4 vUV : TEXCOORD0, float4 vColor : TEXCOORD1, float4 vScreen : TEXCOORD2,
            uniform sampler2D uTex, uniform sampler2D uBackground, uniform sampler2D uReflection, uniform sampler2D uRefraction,
            uniform float4 uFogA, uniform float4 uFogC, uniform float4 uFogColour, uniform float4 uDebug) : COLOR
{
    float textured = uFogColour.w;
    float2 screen = vScreen.xy / vScreen.z * 0.5 + 0.5;
    float depth = vUV.z;
    // Textured 5 and 4 sample pictures this renderer drew (y-up) at the
    // draw's PS2 UV (v down the screen): v is turned over.
    if (textured > 4.5)
        return float4(tex2D(uTex, float2(vUV.x, 1.0 - vUV.y)).rgb, 1.0) * vColor;
    if (textured > 3.5)
    {
        float4 c = float4(tex2D(uRefraction, float2(vUV.x, 1.0 - vUV.y)).rgb, 1.0) * vColor;
        if (c.a < 0.02)
            discard;
        return c;
    }
    if (textured > 2.5)
        return float4(saturate(tex2D(uRefraction, screen).rgb * uDebug.rgb), -uDebug.w);
    if (textured > 1.5) // TEX0 TCC 0: the mirror's alpha is not read; reflectionBegin's ripple
    {
        float2 uv = screen;
        if (uFogC.z > 0.0)
        {
            float band = floor(clamp(1.0 - uv.y, 0.0, 0.999) * 32.0);
            uv.x += (sin(2.0 * (12.0 * band + uFogC.y) * 75.39822 / uFogC.z) + 1.0) * (6.4 * band / uFogC.z + 0.2) / 256.0;
        }
        return float4(saturate(tex2D(uReflection, uv).rgb * uDebug.rgb * vColor.rgb), saturate(vColor.a * -uDebug.w));
    }
    float lod = uFogC.w > 0.0 ? clamp(log2(max(depth, 1e-3)) * uFogC.z + uFogC.y, 0.0, uFogC.w) : 0.0;
    float4 t = textured > 0.5 ? tex2Dlod(uTex, float4(vUV.xy, 0.0, lod)) : float4(0.5019608, 0.5019608, 0.5019608, 1.0); // GS untextured RGB uses vertex / 255
    float alpha = saturate(t.a * (textured > 0.5 ? 2.0 : 1.0) * vColor.a);
    if (alpha < 0.02)
        discard;
    if (uDebug.w > 0.0)
        return float4(uDebug.rgb, 1.0);
    float3 rgb = saturate(t.rgb * vColor.rgb);
    rgb = lerp(uFogColour.rgb, rgb, vUV.w / vUV.z);
    if (uFogA.w > 0.5)
    {
        float f = saturate((depth - uFogA.x) / uFogA.y);
        if (uFogA.z > 0.0)
            f = floor(f * uFogA.z) / uFogA.z;
        rgb = lerp(rgb, tex2D(uBackground, screen).rgb, f);
    }
    return float4(rgb, alpha);
}
)";

    // The plain full-screen vertex program, and the one screenBlur's
    // scaled / turned copies (mode 3) use: no branch on the Vita.
    const char *kQuadVertex = R"(
void main(float2 aPos,
          float4 out oPosition : POSITION,
          float4 out vUV : TEXCOORD0)
{
    oPosition = float4(aPos, 0.0, 1.0);
    vUV = float4(aPos * 0.5 + 0.5, 0.0, 0.0);
}
)";
    const char *kQuadVertexTurned = R"(
void main(float2 aPos, uniform float4 uQuad,
          float4 out oPosition : POSITION,
          float4 out vUV : TEXCOORD0)
{
    float2 c = aPos * uQuad.x;
    float s = sin(uQuad.y), k = cos(uQuad.y);
    oPosition = float4(c.x * k - c.y * s + uQuad.z, c.x * s + c.y * k + uQuad.w, 0.0, 1.0);
    vUV = float4(aPos * 0.5 + 0.5, 0.0, 0.0);
}
)";

    // The bloom mask's quad (mode 8), at a depth of its own: uQuad.x the NDC z.
    const char *kQuadVertexDepth = R"(
void main(float2 aPos, uniform float4 uQuad,
          float4 out oPosition : POSITION,
          float4 out vUV : TEXCOORD0)
{
    oPosition = float4(aPos, uQuad.x, 1.0);
    vUV = float4(aPos * 0.5 + 0.5, 0.0, 0.0);
}
)";

    // No depth textures: the depth modes (8, 11, 12) of the Mac are not used
    // on the Vita; 8 and 11 are the bloom's there (its mask kept in the
    // picture's alpha, see Renderer::bloomMask).
    // One program per mode (MODE defined in front): an "uber" shader with a
    // run-time mode and a loop is more than Vita3K's shader translation (and
    // the real GPU's branching) handles well.
    const char *kQuadFragment = R"(
float4 main(float4 vUV : TEXCOORD0, uniform sampler2D uSrc, uniform sampler2D uSrc2,
            uniform float4 uA, uniform float4 uB, uniform float4 uSize) : COLOR
{
    float2 uv = vUV.xy;
#if MODE == 0
    return float4(tex2D(uSrc, uv).rgb, 1.0);
#elif MODE == 1
    float4 c = tex2D(uSrc, uv) * 0.30;
    c += (tex2D(uSrc, uv + uA.xy) + tex2D(uSrc, uv - uA.xy)) * 0.235;
    c += (tex2D(uSrc, uv + uA.xy * 2.0) + tex2D(uSrc, uv - uA.xy * 2.0)) * 0.12;
    c += (tex2D(uSrc, uv + uA.xy * 3.0) + tex2D(uSrc, uv - uA.xy * 3.0)) * 0.05;
    return c;
#elif MODE == 2
    return lerp(tex2D(uSrc2, uv), tex2D(uSrc, uv), uA.xxxx);
#elif MODE == 3
    return float4(tex2D(uSrc, uv).rgb, uA.x);
#elif MODE == 4
    return float4(saturate(tex2D(uSrc, uv).rgb * uA.rgb), uA.a);
#elif MODE == 5
    return float4(0.0, 0.0, 0.0, uA.x);
#elif MODE == 6
    return float4(1.0, 1.0, 1.0, 1.0);
#elif MODE == 7
    // 4 x 4 reduction of the shadow mask (uSize: its texel size), unrolled.
    float2 base = floor(uv / uSize.xy / 4.0) * 4.0 + 0.5;
    float sum = 0.0;
    sum += tex2D(uSrc, (base + float2(0, 0)) * uSize.xy).r + tex2D(uSrc, (base + float2(1, 0)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(2, 0)) * uSize.xy).r + tex2D(uSrc, (base + float2(3, 0)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(0, 1)) * uSize.xy).r + tex2D(uSrc, (base + float2(1, 1)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(2, 1)) * uSize.xy).r + tex2D(uSrc, (base + float2(3, 1)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(0, 2)) * uSize.xy).r + tex2D(uSrc, (base + float2(1, 2)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(2, 2)) * uSize.xy).r + tex2D(uSrc, (base + float2(3, 2)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(0, 3)) * uSize.xy).r + tex2D(uSrc, (base + float2(1, 3)) * uSize.xy).r;
    sum += tex2D(uSrc, (base + float2(2, 3)) * uSize.xy).r + tex2D(uSrc, (base + float2(3, 3)) * uSize.xy).r;
    return float4(sum / 16.0, sum / 16.0, sum / 16.0, 1.0);
#elif MODE == 8
    return float4(0.0, 0.0, 0.0, uA.x);
#elif MODE == 9
    return float4(0.0, 0.0, 0.0, saturate(tex2D(uSrc, uv).r * uA.x));
#elif MODE == 11
    // 4 x 4 reduction of the bloom mask in the picture's alpha, in the mask colour uB.rgb.
    float2 base = floor(uv / uSize.xy / 4.0) * 4.0 + 0.5;
    float sum = 0.0;
    sum += tex2D(uSrc, (base + float2(0, 0)) * uSize.xy).a + tex2D(uSrc, (base + float2(1, 0)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(2, 0)) * uSize.xy).a + tex2D(uSrc, (base + float2(3, 0)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(0, 1)) * uSize.xy).a + tex2D(uSrc, (base + float2(1, 1)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(2, 1)) * uSize.xy).a + tex2D(uSrc, (base + float2(3, 1)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(0, 2)) * uSize.xy).a + tex2D(uSrc, (base + float2(1, 2)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(2, 2)) * uSize.xy).a + tex2D(uSrc, (base + float2(3, 2)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(0, 3)) * uSize.xy).a + tex2D(uSrc, (base + float2(1, 3)) * uSize.xy).a;
    sum += tex2D(uSrc, (base + float2(2, 3)) * uSize.xy).a + tex2D(uSrc, (base + float2(3, 3)) * uSize.xy).a;
    return float4(uB.rgb * (sum / 16.0), 1.0);
#else
    return float4(tex2D(uSrc, uv).rgb * uB.rgb * uB.a, 1.0);
#endif
}
)";
#endif

    struct Mesh
    {
        GLuint buffer = 0;
        uint32_t count = 0;
        bool dynamic = false; // in this frame's arena, from vertex `first`
        uint32_t first = 0;
        bool indexed = false; // `count` indices: dynamic from indexArena[firstIndex], else in indexBuffer
        uint32_t firstIndex = 0;
        GLuint indexBuffer = 0;
        bool skinned = false; // uploadSkinnedMesh: SkinVertex, posed by skinProgram
#if PS2X_GL_MESH_VAO
        // The vertex layout and index buffer of a kept mesh, made at its
        // first draw: one bind per mesh change instead of 13 GL calls.
        mutable GLuint vao = 0;
#endif
#if PS2X_GL_MESH_POOL
        // 1 + the page holding a kept plain mesh's vertices from `first`
        // (`buffer` is then the page's); 0: the mesh has its own buffer.
        uint32_t page = 0;
#endif
        uint64_t frame = 0;   // the arena it went into (debugging)
        uint64_t used = 0;    // the last frame that drew it (eviction)
        uint64_t bytes = 0;
        uint8_t alphaMin = 0, alphaMax = 255;
        std::vector<std::array<uint8_t, 2>> triangleAlpha;
#if !defined(PS2X_NATIVE_VITA)
        // The CPU copy keeps only the inputs needed to bound screen coverage.
        // Frame-arena meshes can use the original frame vertices and indices.
        std::vector<AlphaPosition> alphaPositions;
        std::vector<AlphaSkinPosition> alphaSkinPositions;
        std::vector<uint32_t> alphaIndices;

        uint64_t alphaPositionBytes() const
        {
            return alphaPositions.capacity() * sizeof(AlphaPosition) +
                   alphaSkinPositions.capacity() * sizeof(AlphaSkinPosition) +
                   alphaIndices.capacity() * sizeof(uint32_t);
        }

        void clearAlphaPositions()
        {
            std::vector<AlphaPosition>().swap(alphaPositions);
            std::vector<AlphaSkinPosition>().swap(alphaSkinPositions);
            std::vector<uint32_t>().swap(alphaIndices);
        }
#endif
    };

    struct Texture
    {
        GLuint name = 0;
        uint32_t clamp = 0; // the wrap set on it (bit 0 s, bit 1 t clamp): new textures repeat
        uint32_t filter = 2; // the min / mag filter set on it (Tuning::textureFilter; 2 trilinear, as uploaded)
        uint32_t levels = 1; // number of uploaded mip levels, including level 0
        uint64_t used = 0;
        uint64_t bytes = 0;
        bool inHeap = false; // vitaGL put it in the newlib heap (its pools were full)
        uint8_t alphaMin = 0, alphaMax = 255; // bounds over every uploaded mip
    };

    template <typename GetAlpha>
    void meshAlphaBounds(Mesh &mesh, uint32_t count, GetAlpha getAlpha)
    {
        mesh.alphaMin = 255;
        mesh.alphaMax = 0;
        mesh.triangleAlpha.clear();
        const uint32_t triangles = count / 3u;
        for (uint32_t i = 0; i < triangles; ++i)
        {
            std::array<uint8_t, 2> range{255, 0};
            for (uint32_t j = 0; j < 3u; ++j)
            {
                const auto alpha = getAlpha(i * 3u + j);
                range[0] = std::min(range[0], alpha[0]);
                range[1] = std::max(range[1], alpha[1]);
            }
            const uint8_t previousAlpha = mesh.alphaMin;
            mesh.alphaMin = std::min(mesh.alphaMin, range[0]);
            mesh.alphaMax = std::max(mesh.alphaMax, range[1]);
            if (mesh.alphaMin == mesh.alphaMax)
                continue;
            if (mesh.triangleAlpha.empty())
            {
                // A uniform mesh needs only its overall range. On the first
                // change, fill in the earlier triangles with their common alpha.
                mesh.triangleAlpha.reserve(triangles);
                mesh.triangleAlpha.resize(i, {previousAlpha, previousAlpha});
            }
            mesh.triangleAlpha.push_back(range);
        }
        if (mesh.alphaMin == mesh.alphaMax)
            std::vector<std::array<uint8_t, 2>>().swap(mesh.triangleAlpha);
    }

    struct Draw
    {
        Draw(uint64_t m, const float c[16], const native_renderer::DrawState &s, float nearPlane) : mesh(m), state(s), nearClip(nearPlane)
        {
            std::memcpy(clip, c, sizeof(clip));
        }
        uint64_t mesh;
        native_renderer::DrawState state;
        float nearClip;
        float clip[16];
    };

#if defined(__ANDROID__)
    // [gl-calls]: could b join a's GL draw if both meshes shared a buffer?
    // Same matrix, texture and every state the draw loop sends.
    bool sameDrawSetup(const Draw &a, const Draw &b)
    {
        const auto &x = a.state, &y = b.state;
        const auto plain = [](const native_renderer::DrawState &s) {
            return !s.shadowVolume && !s.reflectionSample && !s.refractionSample && !s.screenCopy && !s.previousFrame &&
                   !s.fresnel && !s.debugColour && !s.skinPalette;
        };
        return plain(x) && plain(y) && x.texture == y.texture && x.clamp == y.clamp && x.blend == y.blend &&
               x.opacity == y.opacity && x.uvOffset[0] == y.uvOffset[0] && x.uvOffset[1] == y.uvOffset[1] &&
               x.lodK == y.lodK && x.lodScale == y.lodScale && x.maxLod == y.maxLod && x.background == y.background &&
               x.fogged == y.fogged && x.writeDepth == y.writeDepth && x.framebufferOnlyAlphaFail == y.framebufferOnlyAlphaFail &&
               x.alphaReference == y.alphaReference && x.noDepthWrite == y.noDepthWrite && x.overlay == y.overlay &&
               x.screen == y.screen && x.screenDepthTest == y.screenDepthTest && x.lit == y.lit &&
               x.backgroundVertexFog == y.backgroundVertexFog && x.reflectionSource == y.reflectionSource &&
               a.nearClip == b.nearClip && std::memcmp(a.clip, b.clip, sizeof(a.clip)) == 0 &&
               (!x.lit || std::memcmp(x.light, y.light, sizeof(x.light)) == 0);
    }
#endif

#if !defined(PS2X_NATIVE_VITA)
    struct AlphaBounds
    {
        double left = 0, right = 0, bottom = 0, top = 0;
        bool valid = false, computed = false, behindNear = false;

        bool overlaps(const AlphaBounds &other) const
        {
            return left <= other.right && other.left <= right && bottom <= other.top && other.bottom <= top;
        }

        bool offscreen() const
        {
            return valid && (behindNear || right < -1 || left > 1 || top < -1 || bottom > 1);
        }
    };

    // Bound the shader's 32-bit position arithmetic, including fused and
    // separately rounded multiply/add. Magnitudes give an absolute error
    // even when the result nearly cancels. Reject inputs outside the range
    // covered by the bound, and triangles near the clip plane.
    constexpr double kAlphaPositionError = 0x1p-18;
    constexpr float kAlphaPositionLimit = 0x1p32f;

    bool validAlphaInput(float value, float limit = kAlphaPositionLimit)
    {
        // Keep the nonfinite check even in builds that enable fast math.
        uint32_t bits, limitBits;
        std::memcpy(&bits, &value, sizeof(bits));
        std::memcpy(&limitBits, &limit, sizeof(limitBits));
        return (bits & 0x7FFFFFFFu) <= limitBits;
    }

    AlphaBounds projectAlphaPosition(const AlphaPosition &vertex, const AlphaSkinPosition *skin, const Draw &draw,
                                     const float *palette, uint32_t paletteCount, double padX, double padY)
    {
        std::array<double, 3> position = {vertex[0], vertex[1], vertex[2]}, error = {};
        if (!std::all_of(vertex.begin(), vertex.end(), [](float n) { return validAlphaInput(n); }))
            return {};
        if (skin)
        {
            position = {};
            for (int k = 0; k < 3; ++k)
            {
                if (!validAlphaInput(skin->bone[k], static_cast<float>(paletteCount)) || !validAlphaInput(skin->weight[k], 2.0f))
                    return {};
                const float bone = skin->bone[k] + 0.5f;
                if (bone < 0 || bone >= static_cast<float>(paletteCount - 3))
                    return {};
                const float *matrix = palette + static_cast<uint32_t>(bone) * 4u;
                const double weight = skin->weight[k];
                if (!weight)
                    continue; // the uploaded palette was checked for finite values
                for (int axis = 0; axis < 3; ++axis)
                {
                    const double x = matrix[axis] * static_cast<double>(vertex[0]);
                    const double y = matrix[axis + 4] * static_cast<double>(vertex[1]);
                    const double z = matrix[axis + 8] * static_cast<double>(vertex[2]);
                    const double t = matrix[axis + 12];
                    position[axis] += weight * (x + y + z + t);
                    error[axis] += std::abs(weight) * (std::abs(x) + std::abs(y) + std::abs(z) + std::abs(t));
                }
            }
            for (double &v : error)
                v *= kAlphaPositionError;
        }
        double coord[3], margin[3];
        for (int component = 0; component < 3; ++component)
        {
            const int row = component == 2 ? 3 : component; // x, y and w
            coord[component] = draw.clip[12 + row];
            double magnitude = std::abs(coord[component]), inputError = 0;
            for (int axis = 0; axis < 3; ++axis)
            {
                const double coefficient = draw.clip[4 * axis + row];
                const double term = coefficient * position[axis];
                inputError += std::abs(coefficient) * error[axis];
                coord[component] += term;
                magnitude += std::abs(term);
            }
            if (!(magnitude + inputError <= kAlphaPositionLimit))
                return {};
            margin[component] = inputError + kAlphaPositionError * (magnitude + inputError + 1);
        }
        const double w = coord[2] - margin[2];
        if (w < 2 * kNearW)
        {
#if !defined(__ANDROID__)
            // gl_Position.z = w - 0.2. The near plane clips a triangle
            // completely when even the upper bound on every w is below 0.1.
            // Leave a margin for the shader's final subtraction as well.
            if (coord[2] + margin[2] < kNearW - kAlphaPositionError)
                return {0, 0, 0, 0, true, false, true};
#endif
            return {};
        }
        const double x = coord[0] / coord[2], y = coord[1] / coord[2];
        const double dx = (margin[0] + std::abs(x) * margin[2]) / w + kAlphaPositionError * (std::abs(x) + 1) + padX;
        const double dy = (margin[1] + std::abs(y) * margin[2]) / w + kAlphaPositionError * (std::abs(y) + 1) + padY;
        return {x - dx, x + dx, y - dy, y + dy, true};
    }
#endif

    // A colour target, with the framebuffer that draws into it (and its
    // depth/stencil when it has one).
    struct Target
    {
        GLuint texture = 0, fbo = 0, depth = 0;
        uint32_t width = 0, height = 0;
#if defined(__ANDROID__)
        uint64_t retryFrame = 0;
#endif
    };

    struct Renderer
    {
        GLuint mainProgram = 0, quadProgram = 0;
        GLuint skinProgram = 0; // the main program posing a skinned mesh's bind pose first (0: not built)
        GLuint shadowVolumeProgram = 0;
        GLint shadowClipLocation = -1;
#if defined(__ANDROID__)
        bool hasDepthClamp = false;
        GLint shadowDepthLocation = -1;
#endif
#if !defined(PS2X_NATIVE_VITA)
        float maxAnisotropy = 1.0f;
#endif
#if defined(PS2X_NATIVE_VITA)
        GLuint quadPrograms[12] = {}; // by mode (8 and 11: the bloom mask's, see kQuadFragment)
#endif
        GLuint quadBuffer = 0, blurBuffer = 0, vao = 0;
#if defined(__ANDROID__)
        // GL work per frame, logged every 5 s by the render thread.
        struct CallCounts { uint64_t frames = 0, meshDraws = 0, quads = 0, targets = 0, vaos = 0, records = 0,
                            alphaRanges = 0, alphaDepth = 0, alphaSplit = 0, joinable = 0, sameMatrix = 0, textures = 0; } calls;
        uint64_t nextCallLogUs = 0;
#endif
#if PS2X_GL_MESH_VAO
        GLuint boundVao = 0;
        GLuint arenaVaos[3][2] = {}; // by arena buffer, plain or skinned
        std::vector<GLuint> deadVaos;
#endif
#if PS2X_GL_MESH_POOL
        struct MeshPage
        {
            GLuint buffer = 0, vao = 0;
            uint32_t capacity = 0, top = 0;                      // in vertices
            std::vector<std::pair<uint32_t, uint32_t>> free;     // (first, count), sorted, merged
        };
        struct DeadRange
        {
            uint64_t frame;
            uint32_t page, first, count;
        };
        static constexpr uint32_t kPageVertices = 1u << 16;      // 2.4 MB of plain vertices: a driver that copies a page in use copies little
        std::vector<MeshPage> meshPages;
        std::vector<DeadRange> deadRanges; // reused once the GPU can no longer read them
        bool poolAllocate(uint32_t count, uint32_t &page, uint32_t &first)
        {
            if (!count)
                return false;
            for (uint32_t i = 0; i < meshPages.size(); ++i)
            {
                MeshPage &p = meshPages[i];
                for (auto it = p.free.begin(); it != p.free.end(); ++it)
                {
                    if (it->second < count)
                        continue;
                    page = i;
                    first = it->first;
                    it->first += count;
                    it->second -= count;
                    if (!it->second)
                        p.free.erase(it);
                    return true;
                }
                if (p.capacity - p.top >= count)
                {
                    page = i;
                    first = p.top;
                    p.top += count;
                    return true;
                }
            }
            MeshPage p;
            p.capacity = std::max(kPageVertices, count);
            glGenBuffers(1, &p.buffer);
            if (!p.buffer)
                return false;
            glBindBuffer(GL_ARRAY_BUFFER, p.buffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(p.capacity) * sizeof(native_renderer::Vertex), nullptr, GL_STATIC_DRAW);
            if (glGetError() != GL_NO_ERROR)
            {
                glDeleteBuffers(1, &p.buffer);
                return false;
            }
            p.top = count;
            page = static_cast<uint32_t>(meshPages.size());
            first = 0;
            meshPages.push_back(std::move(p));
            return true;
        }
        void poolFree(uint32_t page, uint32_t first, uint32_t count)
        {
            MeshPage &p = meshPages[page];
            if (first + count == p.top)
            {
                p.top = first;
                // A free range now ending at the top joins it.
                while (!p.free.empty() && p.free.back().first + p.free.back().second == p.top)
                {
                    p.top = p.free.back().first;
                    p.free.pop_back();
                }
                return;
            }
            auto it = std::lower_bound(p.free.begin(), p.free.end(), std::make_pair(first, 0u));
            it = p.free.insert(it, {first, count});
            if (std::next(it) != p.free.end() && it->first + it->second == std::next(it)->first)
            {
                it->second += std::next(it)->second;
                p.free.erase(std::next(it));
            }
            if (it != p.free.begin() && std::prev(it)->first + std::prev(it)->second == it->first)
            {
                std::prev(it)->second += it->second;
                p.free.erase(it);
            }
        }
        // The mesh's range goes back to its page three frames on (the arena's
        // rotation): the frames in flight may still read it.
        void releasePooled(Mesh &mesh)
        {
            if (!mesh.page)
                return;
            deadRanges.push_back({arenaFrame, mesh.page - 1u, mesh.first, mesh.count});
            mesh.page = 0;
            mesh.buffer = 0;
            mesh.first = 0;
        }
        void freeDeadRanges()
        {
            size_t kept = 0;
            for (const DeadRange &d : deadRanges)
            {
                if (d.frame + 3u <= arenaFrame)
                    poolFree(d.page, d.first, d.count);
                else
                    deadRanges[kept++] = d;
            }
            deadRanges.resize(kept);
        }
#endif
        // Uniform locations by (program, name): the names are string literals,
        // so their address is the key (no string built per call: that was 41%
        // of the Vita's time).
        struct UniformKey
        {
            GLuint program;
            const char *name;
            bool operator==(const UniformKey &o) const { return program == o.program && name == o.name; }
        };
        struct UniformKeyHash
        {
            size_t operator()(const UniformKey &k) const { return std::hash<const void *>()(k.name) ^ (static_cast<size_t>(k.program) * 0x9E3779B1u); }
        };
        std::unordered_map<UniformKey, GLint, UniformKeyHash> uniforms;
        Target colorPlain; // the picture's colour alone (passes that read its depth)
        Target color, background, backgroundSmall, shadowMask, reflection, refraction, refractionHalf, snapshot;
#if !defined(__ANDROID__)
        Target glowLayer;
#endif
#if !defined(PS2X_NATIVE_VITA)
        Target waterRefraction, waterRefractionHalf; // higher-resolution copies for layer 9 only
#endif
        Target previous; // the last frame shown (feedbackBlur)
        bool previousReady = false;
        // Tuning midFrameRedraw: the picture up to a mid-frame effect's layer
        // drawn again into a target of its own (one per effect), and the
        // heat haze's 256 x 256 copy apart from the water's.
        Target prefix[3], hazeSmall[3]; // one reduced haze source per bounded prefix slot
        Target shownFrame[2]; // what the host shows, alternately (the GPU draws later: never the target being drawn)
        int shownIndex = 0;
        Target glowSmall[4]; // bossDeathEffect reduction: 256, 128, 64, 64
        Target bloomTex[3];
        bool bloomHistory = false;
        // The GS chain (as Metal): 0 mask 256, 1 128, 2 64, 3 64 lerped, 4 64 history, 5 128, 6 256.
        Target gsBloom[7];
        bool gsBloomHistory = false;
#if defined(PS2X_NATIVE_GL_DESKTOP)
        Target solarMask, solarHistory;
        GLuint solarProgram = 0, solarBuffer = 0;
        struct SolarUniforms
        {
            GLint pass, size, rect, uv, tint, z, scale;
        } solarUniforms{};
        bool solarInitialized = false, solarHistoryValid = false;
        PalSolarFlare solarFlare;
#endif
        uint32_t width = 0, height = 0;
#if defined(__linux__) && !defined(__ANDROID__)
        // Opt-in investigation only: the first 240 frames containing the
        // underwater screen-copy layer. Readbacks intentionally synchronize GL.
        uint32_t waterCopyTraceFrames = 0, waterCopyTraceDraws = 0;
        bool waterCopyTraceActive = false;
        const Target *waterCopyTraceTarget(GLuint texture) const
        {
            for (const Target *t : {&color, &snapshot, &refraction, &refractionHalf,
                                    &hazeSmall[0], &hazeSmall[1], &hazeSmall[2], &previous,
                                    &prefix[0], &prefix[1], &prefix[2]})
                if (texture && t->texture == texture) return t;
            return nullptr;
        }
        void traceWaterCopy(const char *stage, const Target &target, const Target *input = nullptr,
                            uint32_t order = 0, GLuint sampled = 0)
        {
            if (!waterCopyTraceActive) return;
            GLint readFbo = 0, readBuffer = 0, drawFbo = 0, alignment = 0, rowLength = 0;
            GLint skipRows = 0, skipPixels = 0, packBuffer = 0, activeTexture = 0, sampledBinding = 0;
            GLint viewport[4] = {};
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
            glGetIntegerv(GL_READ_BUFFER, &readBuffer);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment); glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows); glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
            glActiveTexture(GL_TEXTURE3); glGetIntegerv(GL_TEXTURE_BINDING_2D, &sampledBinding);
            glActiveTexture(activeTexture);
            GLenum before = GL_NO_ERROR, error = GL_NO_ERROR;
            uint32_t beforeCount = 0;
            for (int i = 0; i < 16; ++i) {
                const GLenum e = glGetError();
                if (e == GL_NO_ERROR) break;
                if (!beforeCount++) before = e;
            }
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0); glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, target.fbo); glReadBuffer(GL_COLOR_ATTACHMENT0);
            const GLenum status = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER);
            std::vector<uint8_t> pixels(size_t(target.width) * target.height * 4u);
            if (status == GL_FRAMEBUFFER_COMPLETE && !pixels.empty())
                glReadPixels(0, 0, target.width, target.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            error = glGetError();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo); glReadBuffer(readBuffer);
            glPixelStorei(GL_PACK_ALIGNMENT, alignment); glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
            glPixelStorei(GL_PACK_SKIP_ROWS, skipRows); glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, packBuffer);
            uint64_t sum[3] = {}, hash = 14695981039346656037ull;
            for (size_t i = 0; i < pixels.size(); i += 4u)
                for (int c = 0; c < 3; ++c) {
                    sum[c] += pixels[i + c]; hash = (hash ^ pixels[i + c]) * 1099511628211ull;
                }
            const double count = std::max(size_t(1), pixels.size() / 4u);
            std::fprintf(stderr, "[water-copy] frame=%llu trace=%u stage=%s order=%u "
                         "in=%u/%u/%ux%u out=%u/%u/%ux%u drawFbo=%d viewport=%d,%d,%d,%d "
                         "sample=%u bound3=%d rgb=%.6f,%.6f,%.6f hash=%016llx status=%x errors=%x/%u/%x\n",
                         (unsigned long long)arenaFrame, waterCopyTraceFrames, stage, order,
                         input ? input->texture : 0, input ? input->fbo : 0,
                         input ? input->width : 0, input ? input->height : 0,
                         target.texture, target.fbo, target.width, target.height, drawFbo,
                         viewport[0], viewport[1], viewport[2], viewport[3], sampled, sampledBinding,
                         sum[0] / count, sum[1] / count, sum[2] / count, (unsigned long long)hash,
                         status, before, beforeCount, error);
        }
        void traceWaterGeometry(const Draw &draw, const Mesh &mesh)
        {
            GLboolean depthMask = GL_FALSE;
            GLint depthFunc = 0;
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask); glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
            const bool available = mesh.dynamic && !mesh.skinned && !mesh.indexed && mesh.frame == arenaFrame &&
                size_t(mesh.first) <= arena.size() && mesh.count <= arena.size() - size_t(mesh.first);
            std::fprintf(stderr, "[water-copy-depth] frame=%llu trace=%u test=%u func=%x mask=%u "
                         "geometry=%s dynamic=%u indexed=%u meshFrame=%llu\n",
                         (unsigned long long)arenaFrame, waterCopyTraceFrames, glIsEnabled(GL_DEPTH_TEST), depthFunc,
                         depthMask, available ? "arena" : "unavailable", mesh.dynamic, mesh.indexed,
                         (unsigned long long)mesh.frame);
            if (!available) return;
            // x/y/z/w of the actual shader clip position, followed by UV and
            // NDC x/y. No guest reads and no assumption about static GPU meshes.
            float low[8], high[8];
            std::fill_n(low, 8, INFINITY); std::fill_n(high, 8, -INFINITY);
            uint32_t invalid = 0, outside[6] = {}, alphaLow = 255, alphaHigh = 0;
            uint32_t rgbaLow[3] = {255, 255, 255}, rgbaHigh[3] = {};
            uint64_t hash = 14695981039346656037ull;
            for (uint32_t i = 0; i < mesh.count; ++i) {
                const native_renderer::Vertex &v = arena.data()[size_t(mesh.first) + i];
                float c[4];
                for (int k = 0; k < 4; ++k)
                    c[k] = draw.clip[k] * v.x + draw.clip[4 + k] * v.y + draw.clip[8 + k] * v.z + draw.clip[12 + k];
                const float q[8] = {c[0], c[1], c[3] - 0.2f, c[3], v.u + draw.state.uvOffset[0],
                                    v.v + draw.state.uvOffset[1], c[0] / c[3], c[1] / c[3]};
                bool finite = true;
                for (int k = 0; k < 8; ++k) {
                    finite = finite && std::isfinite(q[k]);
                    if (std::isfinite(q[k])) { low[k] = std::min(low[k], q[k]); high[k] = std::max(high[k], q[k]); }
                    uint32_t bits; std::memcpy(&bits, q + k, sizeof(bits));
                    for (int b = 0; b < 4; ++b) hash = (hash ^ ((bits >> (8 * b)) & 255u)) * 1099511628211ull;
                }
                invalid += !finite;
                for (int k = 0; k < 3; ++k) {
                    outside[k * 2] += q[k] < -q[3]; outside[k * 2 + 1] += q[k] > q[3];
                }
                const uint8_t rgb[3] = {v.r, v.g, v.b};
                for (int k = 0; k < 3; ++k) { rgbaLow[k] = std::min(rgbaLow[k], uint32_t(rgb[k])); rgbaHigh[k] = std::max(rgbaHigh[k], uint32_t(rgb[k])); }
                alphaLow = std::min(alphaLow, uint32_t(v.a)); alphaHigh = std::max(alphaHigh, uint32_t(v.a));
            }
            std::fprintf(stderr, "[water-copy-geometry] frame=%llu trace=%u vertices=%u invalid=%u "
                         "clipX=%g..%g clipY=%g..%g clipZ=%g..%g clipW=%g..%g uv=%g..%g,%g..%g "
                         "ndc=%g..%g,%g..%g outside=%u,%u,%u,%u,%u,%u rgba=%u..%u,%u..%u,%u..%u,%u..%u hash=%016llx\n",
                         (unsigned long long)arenaFrame, waterCopyTraceFrames, mesh.count, invalid,
                         low[0], high[0], low[1], high[1], low[2], high[2], low[3], high[3],
                         low[4], high[4], low[5], high[5], low[6], high[6], low[7], high[7],
                         outside[0], outside[1], outside[2], outside[3], outside[4], outside[5],
                         rgbaLow[0], rgbaHigh[0], rgbaLow[1], rgbaHigh[1], rgbaLow[2], rgbaHigh[2], alphaLow, alphaHigh,
                         (unsigned long long)hash);
        }
#endif
        // What is bound now (render() starts from nothing known: the host
        // draws with its own state between frames). Binding only on a change
        // keeps vitaGL from redoing its per-call work every draw.
        GLuint boundFbo = ~0u, boundProgram = ~0u;
        // Vita bloom: after its mask is written into the picture's alpha
        // (bloomMask), the rest of the frame leaves the alpha alone.
        bool keepAlpha = false;
        std::unordered_map<uint64_t, Mesh> meshes;
        std::unordered_map<uint64_t, Texture> textures;
        // What they hold (GPU memory: on the Vita vitaGL's pools, else the
        // newlib heap), kept as they change: the eviction budget and [gl:mem].
        uint64_t textureBytes = 0, textureHeapBytes = 0, meshBytes = 0, skinnedBytes = 0;
        void forget(const Mesh &m)
        {
            meshBytes -= m.bytes;
            if (m.skinned)
                skinnedBytes -= m.bytes;
        }
        void forget(const Texture &t)
        {
            textureBytes -= t.bytes;
            if (t.inHeap)
                textureHeapBytes -= t.bytes;
        }
        std::vector<Draw> draws;
        std::vector<uint64_t> drawOrder; // layer << 32 | index: the draws in layer order, stable (sorting the draws themselves moved ~450 bytes each)
#if !defined(PS2X_NATIVE_VITA)
        // Indexed skin vertices are shared by multiple triangles of a draw.
        std::vector<AlphaBounds> alphaVertexBounds;
#endif
        // The draw loop's state as last set (pass() forgets it whenever
        // something else may have changed it): a call is made only for a
        // change. vitaGL redoes work on every call (a blend change patches
        // the fragment program; each uniform call looks its parameter up).
        struct DrawCache
        {
            int blend = -1, depthTest = -1, depthMask = -1;
            GLuint buffer = ~0u, texture = ~0u;
        } cache;
        // The main program's per-draw uniforms: locations looked up once, the
        // last values sent (kept across frames: nothing else sets them).
        enum MainUniform
        {
            uClip, uDirections, uColours, uMisc, uFogA, uFogB, uFogC, uFogColour, uDebug, uAlphaTest, kMainUniforms
        };
        // [0] mainProgram, [1] skinProgram (the same uniforms, kept apart).
        GLint mainLocation[2][kMainUniforms] = {};
        float mainLast[2][kMainUniforms][16] = {};
        int mainLastCount[2][kMainUniforms] = {};
        int mainSlot = 0; // the one in use
        GLint skinPaletteLocation = -1;
        uint64_t skinPaletteSent = ~0ull; // frame << 32 | handle: what skinProgram's palette holds
        std::vector<float> palettes;      // this frame's skin palettes (framePalette)
        void uniform4(MainUniform slot, const float *v, int count)
        {
            float *last = mainLast[mainSlot][slot];
            const int n = count * 4;
            if (mainLastCount[mainSlot][slot] == count)
            {
                bool same = true;
                for (int i = 0; i < n && same; ++i)
                    same = last[i] == v[i];
                if (same)
                    return;
            }
            for (int i = 0; i < n; ++i)
                last[i] = v[i];
            mainLastCount[mainSlot][slot] = count;
            glUniform4fv(mainLocation[mainSlot][slot], count, v);
        }
        // This frame's dynamic vertices (and the indices of the indexed ones).
        // Grown without clearing what is added (frameMesh hands out room
        // that is written once, in place).
        template <typename T>
        struct Arena
        {
            std::unique_ptr<T[]> items;
            size_t count = 0, capacity = 0;
            bool empty() const { return count == 0; }
            size_t size() const { return count; }
            const T *data() const { return items.get(); }
            void clear() { count = 0; }
            size_t bytes() const { return capacity * sizeof(T); }
            // nullptr when the heap has no room (the caller leaves the mesh out).
            T *grow(size_t n)
            {
                if (count + n > capacity)
                {
                    // Doubling, but by at most 1M items past what is asked
                    // (the old and the new block are both held while copying).
                    const size_t want = std::max(count + n, std::min(capacity * 2u + 4096u, count + n + (1u << 20)));
                    std::unique_ptr<T[]> bigger(new (std::nothrow) T[want]);
                    if (!bigger)
                        return nullptr;
                    if (count)
                        std::memcpy(bigger.get(), items.get(), count * sizeof(T));
                    items = std::move(bigger);
                    capacity = want;
                }
                T *at = items.get() + count;
                count += n;
                return at;
            }
            bool append(const T *from, size_t n)
            {
                if (!n)
                    return true;
                T *at = grow(n);
                if (at)
                    std::memcpy(at, from, n * sizeof(T));
                return at != nullptr;
            }
            // Gives back room a bigger frame left (empty arenas only).
            void trim(size_t keep)
            {
                if (count || capacity <= keep)
                    return;
                std::unique_ptr<T[]> smaller(keep ? new (std::nothrow) T[keep] : nullptr);
                if (keep && !smaller)
                    return;
                items = std::move(smaller);
                capacity = keep;
            }
        };
        Arena<native_renderer::Vertex> arena;
        Arena<uint32_t> indexArena;
        GLuint arenaBuffers[3] = {};                 // in turn: the GPU may still read the last two
        GLuint indexBuffers[3] = {};                 // the same for indexArena
        int arenaIndex = 0;
        uint64_t arenaFrame = 0;
        // [gl:tex] every 300 frames (the Vita's log; SOTC_GL_TEX_LOG elsewhere):
        // draws whose texture is not here (drawn white), uploads, GL errors.
        struct
        {
            uint64_t missing = 0, uploads = 0, errors = 0;
            uint32_t lastError = 0;
        } texStats;
        void evictUnused(); // per-frame meshes no frame made for a while (the kept ones: GlBackend::evictKept)
        // Uploads and per-frame meshes of the frame being drawn, made by the
        // game thread (GlBackend) and applied by the render thread before it
        // draws (only that thread makes GL calls).
        struct Upload
        {
            enum Kind : uint8_t
            {
                MeshKind,
                SkinnedKind,
                TextureKind
            } kind = MeshKind;
            uint64_t id = 0;
            uint32_t count = 0, width = 0, height = 0, levels = 1;
            std::vector<uint8_t> bytes; // vertices, or the texture's levels
            std::vector<uint32_t> indices;
        };
        struct FrameMesh // a per-frame mesh: a range of this frame's arena
        {
            uint64_t id;
            uint32_t first, count, firstIndex;
            bool indexed;
        };
        std::vector<Upload> uploads;
        std::vector<FrameMesh> frameMeshes;
        std::vector<GLuint> deadBuffers, deadTextures; // evicted (GlBackend::evictKept): deleted before the next frame
#if PS2X_GL_MESH_VAO
        void releaseVao(const Mesh &mesh)
        {
            if (!mesh.vao)
                return;
            deadVaos.push_back(mesh.vao);
            mesh.vao = 0;
        }
#endif
        void applyUploads();
        void applyUploadList(std::vector<Upload> &list); // and empties it
        void uploadMesh(uint64_t id, const native_renderer::Vertex *vertices, uint32_t count);
        void uploadSkinned(uint64_t id, const native_renderer::SkinVertex *vertices, uint32_t count, const uint32_t *indices, uint32_t indexCount);
        void uploadTexture(uint64_t id, uint32_t width, uint32_t height, const uint8_t *rgba, uint32_t levels);
        // What the last frame drawn cost (the render thread's): read at the next hand-over.
        struct
        {
            uint64_t renderUs = 0, readbackUs = 0, presentUs = 0;
            uint32_t targets = 0;
#if defined(__ANDROID__)
            bool sharedPublishAttempted = false;
#endif
        } stats;
        std::vector<native_renderer::ScreenBlur> blurs;
        native_renderer::Fog fog;
        native_renderer::Bloom bloom;
        native_renderer::GlowComposite glow;
        native_renderer::DepthOfField dof;
        bool hold = false; // holdFrame: uploads only, not drawn or shown
        uint32_t view = 0; // native_renderer::frameView at endFrame

        native_renderer::detail::FrameOutput output;
        std::vector<uint8_t> readbackPixels;
#ifdef PS2X_NATIVE_GL_SHARED
        struct PresentationSlot
        {
            Target target;
            GLsync ready = nullptr;  // producer finished writing
            GLsync sampled = nullptr; // presenter finished reading
            uint64_t revision = 0;
            uint64_t publishedAt = 0;
            uint32_t view = 0;
            bool leased = false;
        };
        // The presenter can keep the current and previous frames for
        // interpolation. Leave room for a published frame and one more write.
        std::array<PresentationSlot, 4> sharedSlots;
        int sharedLatest = -1;
        std::condition_variable sharedFramePublished;
        uint64_t pixelRevision = 0;
        uint64_t bufferedAfter = 0;
        bool sharePresentation = false;
#if defined(_WIN32) && !defined(__linux__)
        uint64_t nextSharedFenceTrace = 0;
        unsigned sharedFenceSamples = 0, sharedFencePending = 0, sharedFenceSpares = 0;
#endif
#if defined(__ANDROID__)
        static constexpr bool bufferPresentation = false;
#else
#if defined(__linux__)
        // Keep slot history ready across cap changes. In this opt-in mode
        // the presenter can still wait when there is no new frame.
        const bool bufferAt30 = [] {
            const char *value = std::getenv("SOTC_NATIVE_SHARED_BUFFER");
            return value && std::strcmp(value, "cap30") == 0;
        }();
#else
        static constexpr bool bufferAt30 = false;
#endif
        const bool bufferPresentation = bufferAt30 || [] {
            if (const char *value = std::getenv("SOTC_NATIVE_SHARED_BUFFER"))
                return std::strcmp(value, "1") == 0;
#if defined(_WIN32)
            // Windows does not wait for an imminent shared frame. Retain one
            // fresh frame during catch-up so the next swap can use it.
            return true;
#else
            return false;
#endif
        }();
#endif
#endif
#if defined(__ANDROID__)
        uint64_t readbacks = 0, readbackUs = 0;
#endif

        static GLuint compile(GLenum type, const char *source)
        {
#if defined(PS2X_NATIVE_VITA)
            type = type == GL_VERTEX_SHADER ? GL_CG_VERTEX_SHADER_EXT : GL_CG_FRAGMENT_SHADER_EXT;
#endif
            GLuint shader = glCreateShader(type);
#if defined(PS2X_NATIVE_VITA)
            glShaderSource(shader, 1, &source, nullptr);
#else
#if defined(__ANDROID__)
            constexpr const char *version = "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n";
#else
            constexpr const char *version = "#version 330 core\n";
#endif
            const char *parts[] = {version, source};
            glShaderSource(shader, 2, parts, nullptr);
#endif
            glCompileShader(shader);
            GLint ok = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            if (!ok)
            {
                char log[4096] = {};
                GLsizei length = 0;
                glGetShaderInfoLog(shader, sizeof(log), &length, log);
                std::cerr << "[native:gl] shader error: " << std::string(log, std::min<size_t>(length, sizeof(log))) << std::endl;
            }
            return shader;
        }

        static GLuint program(const char *vertex, const char *fragment, std::initializer_list<const char *> attributes)
        {
            const GLuint p = glCreateProgram();
            if (!p)
                return 0;
            const GLuint vertexShader = compile(GL_VERTEX_SHADER, vertex);
            const GLuint fragmentShader = compile(GL_FRAGMENT_SHADER, fragment);
            for (const GLuint shader : {vertexShader, fragmentShader})
                if (shader)
                    glAttachShader(p, shader);
            GLuint index = 0;
            for (const char *name : attributes)
                glBindAttribLocation(p, index++, name);
            glLinkProgram(p);
            GLint ok = 0;
            glGetProgramiv(p, GL_LINK_STATUS, &ok);
#if !defined(PS2X_NATIVE_VITA)
            for (const GLuint shader : {vertexShader, fragmentShader})
                if (shader)
                {
                    glDetachShader(p, shader);
                    glDeleteShader(shader);
                }
#endif
            if (!ok)
            {
                std::cerr << "[native:gl] link failed" << std::endl;
#if !defined(PS2X_NATIVE_VITA)
                glDeleteProgram(p);
#endif
                return 0;
            }
            return p;
        }

        GLint uniform(bool main, const char *name)
        {
            const GLuint program = main ? mainProgram : quadProgram;
            const UniformKey key{program, name};
            auto it = uniforms.find(key);
            if (it != uniforms.end())
                return it->second;
            const GLint location = glGetUniformLocation(program, name);
            uniforms.emplace(key, location);
            return location;
        }

        // The full-screen pass program for a mode (one program per mode on the Vita).
        void useQuad(int mode)
        {
#if defined(PS2X_NATIVE_VITA)
            if (mode >= 0 && mode < 12 && quadPrograms[mode])
                quadProgram = quadPrograms[mode];
#else
            (void)mode;
#endif
            useProgram(quadProgram);
        }

        void useProgram(GLuint p)
        {
            if (p == boundProgram)
                return;
            glUseProgram(p);
            boundProgram = p;
            mainSlot = p == skinProgram && skinProgram ? 1 : 0;
        }

        // The main vertex program posing a skinned mesh first: up to three
        // palette matrices by weight, position and normal (camera space),
        // then the main program's own work on them.
        static std::string skinnedVertex(const char *main)
        {
            std::string head = main;
            const size_t open = head.find("{\n", head.find("void main("));
            if (open == std::string::npos)
                return std::string();
            std::string body = head.substr(open + 2);
            head.resize(open + 2);
            for (const auto &[from, to] : {std::pair<std::string, std::string>{"aPos", "sPos"}, {"aNormal", "sNormal"}})
                for (size_t at = body.find(from); at != std::string::npos; at = body.find(from, at + to.size()))
                    body.replace(at, from.size(), to);
            const std::string size = std::to_string(native_renderer::kSkinPaletteQwords);
#if !defined(PS2X_NATIVE_VITA)
            const std::string uv = "layout(location = 3) in vec2 aUV;\n";
            const size_t at = head.find(uv);
            if (at == std::string::npos)
                return std::string();
            head.insert(at + uv.size(), "layout(location = 4) in vec3 aBones;\nlayout(location = 5) in vec3 aWeights;\nuniform vec4 uPalette[" + size + "];\n");
            const std::string pose = R"(    vec3 sPos = vec3(0.0), sNormal = vec3(0.0);
    for (int k = 0; k < 3; ++k)
    {
        int b = int(aBones[k] + 0.5);
        float w = aWeights[k];
        sPos += w * (uPalette[b].xyz * aPos.x + uPalette[b + 1].xyz * aPos.y + uPalette[b + 2].xyz * aPos.z + uPalette[b + 3].xyz);
        sNormal += w * (uPalette[b].xyz * aNormal.x + uPalette[b + 1].xyz * aNormal.y + uPalette[b + 2].xyz * aNormal.z);
    }
)";
#else
            const std::string uv = "float2 aUV,";
            const size_t at = head.find(uv);
            if (at == std::string::npos)
                return std::string();
            head.insert(at + uv.size(), " float3 aBones, float3 aWeights, uniform float4 uPalette[" + size + "],");
            std::string pose = "    float3 sPos = float3(0.0, 0.0, 0.0), sNormal = float3(0.0, 0.0, 0.0);\n";
            for (const char *k : {"x", "y", "z"})
            {
                const std::string b = std::string("(int)(aBones.") + k + " + 0.5)", w = std::string("aWeights.") + k;
                pose += "    {\n        int b = " + b + ";\n";
                pose += "        sPos += " + w + " * (uPalette[b].xyz * aPos.x + uPalette[b + 1].xyz * aPos.y + uPalette[b + 2].xyz * aPos.z + uPalette[b + 3].xyz);\n";
                pose += "        sNormal += " + w + " * (uPalette[b].xyz * aNormal.x + uPalette[b + 1].xyz * aNormal.y + uPalette[b + 2].xyz * aNormal.z);\n    }\n";
            }
#endif
            return head + pose + body;
        }

        bool init()
        {
#if defined(__ANDROID__)
            if (eglGetCurrentContext() == EGL_NO_CONTEXT)
                return false;
            GLint extensionCount = 0;
            glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
            for (GLint i = 0; i < extensionCount; ++i)
            {
                const auto *extension = reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i));
                if (extension && (std::strcmp(extension, "GL_EXT_depth_clamp") == 0 ||
                                  std::strcmp(extension, "GL_NV_depth_clamp") == 0))
                {
                    hasDepthClamp = true;
                    break;
                }
            }
#endif
            mainProgram = program(kMainVertex, kMainFragment, {"aPos", "aNormal", "aColor", "aUV"});
#if defined(PS2X_NATIVE_VITA)
            for (int mode : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})
            {
                const std::string source = "#define MODE " + std::to_string(mode) + "\n" + kQuadFragment;
                quadPrograms[mode] = program(mode == 3 ? kQuadVertexTurned : (mode == 8 ? kQuadVertexDepth : kQuadVertex), source.c_str(), {"aPos"});
                if (!quadPrograms[mode])
                    return false;
                quadProgram = quadPrograms[mode];
                glUseProgram(quadProgram);
                glUniform1i(uniform(false, "uSrc"), 0);
                glUniform1i(uniform(false, "uSrc2"), 1);
            }
            quadProgram = quadPrograms[0];
#else
            quadProgram = program(kQuadVertex, kQuadFragment, {"aPos"});
#endif
            if (!mainProgram || !quadProgram)
                return false;
#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
            // The main program would shade every layer of the volumes and, as it can
            // discard, keep the GPU from testing depth and stencil before that.
            std::string volumeVertex = kShadowVolumeVertex;
#if defined(__ANDROID__)
            if (!hasDepthClamp)
                volumeVertex.insert(0, "#define CLAMP_DEPTH\n");
#endif
            shadowVolumeProgram = program(volumeVertex.c_str(), kShadowVolumeFragment, {"aPos"});
            if (shadowVolumeProgram)
                shadowClipLocation = glGetUniformLocation(shadowVolumeProgram, "uClip");
#endif
#if defined(__ANDROID__)
            shadowDepthLocation = glGetUniformLocation(mainProgram, "uClampShadowDepth");
#endif
#if !defined(PS2X_NATIVE_VITA)
            maxAnisotropy = queryMaxAnisotropy();
            {
                // The render targets are textures with framebuffers.
                GLint texture = 0, renderbuffer = 0, viewport[2] = {};
                glGetIntegerv(GL_MAX_TEXTURE_SIZE, &texture);
                glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &renderbuffer);
                glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport);
                GLint limit = texture;
                for (const GLint other : {renderbuffer, viewport[0], viewport[1]})
                    if (other > 0)
                        limit = limit > 0 ? std::min(limit, other) : other;
                if (limit > 0)
                    native_renderer::detail::setRenderTargetLimit(static_cast<uint32_t>(limit));
                std::cerr << "[native:gl] render targets up to " << limit << " pixels (render scale up to "
                          << native_renderer::renderScaleLimit() << "x)" << std::endl;
            }
#if defined(__ANDROID__)
            ps2x::android::setMaxAnisotropy(maxAnisotropy);
#endif
            std::cerr << "[native:gl] maximum texture anisotropy " << maxAnisotropy << 'x' << std::endl;
            glGenVertexArrays(1, &vao);
            glBindVertexArray(vao);
#endif
            const float tri[6] = {-1, -1, 3, -1, -1, 3};
            glGenBuffers(1, &quadBuffer);
            glBindBuffer(GL_ARRAY_BUFFER, quadBuffer);
            glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
            const float corners[12] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
            glGenBuffers(1, &blurBuffer);
            glBindBuffer(GL_ARRAY_BUFFER, blurBuffer);
            glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
            {
                const std::string skin = skinnedVertex(kMainVertex);
                skinProgram = skin.empty() ? 0 : program(skin.c_str(), kMainFragment, {"aPos", "aNormal", "aColor", "aUV", "aBones", "aWeights"});
                if (!skinProgram)
                    std::cerr << "[native:gl] no skinning program: skinned meshes posed on the CPU" << std::endl;
            }
            for (int slot = 0; slot < 2; ++slot)
            {
                const GLuint p = slot ? skinProgram : mainProgram;
                if (!p)
                    continue;
                glUseProgram(p);
                const char *names[kMainUniforms] = {"uClip", "uDirections", "uColours", "uMisc", "uFogA", "uFogB", "uFogC", "uFogColour", "uDebug", "uAlphaTest"};
                for (int i = 0; i < kMainUniforms; ++i)
                    mainLocation[slot][i] = glGetUniformLocation(p, names[i]);
                glUniform1i(glGetUniformLocation(p, "uTex"), 0);
                glUniform1i(glGetUniformLocation(p, "uBackground"), 1);
                glUniform1i(glGetUniformLocation(p, "uReflection"), 2);
                glUniform1i(glGetUniformLocation(p, "uRefraction"), 3);
                if (slot)
                    skinPaletteLocation = glGetUniformLocation(p, "uPalette");
            }
            if (skinProgram && skinPaletteLocation < 0)
            {
                std::cerr << "[native:gl] the skinning program has no palette: skinned meshes posed on the CPU" << std::endl;
                skinProgram = 0;
            }
            glUseProgram(quadProgram);
            glUniform1i(uniform(false, "uSrc"), 0);
            glUniform1i(uniform(false, "uSrc2"), 1);
            glUniform1i(uniform(false, "uDepth"), 2);
#if defined(PS2X_NATIVE_VITA)
            probeEmulator();
            if (native_renderer::tuning().warmShaders)
                warmShaders();
#endif
            return true;
        }

#if defined(PS2X_NATIVE_VITA)
        // A GXM fragment program carries its blend state: vitaGL patches a
        // program again when it is drawn with other blending, and the shader
        // patcher keeps each patched copy. The first draw of a program with a
        // blend state not seen before made that patch mid-game (a cut, a new
        // effect). Done here for every program and blend state the renderer
        // uses, into a 1 x 1 target (Tuning warmShaders, SOTC_GL_WARM).
        void warmShaders()
        {
            const uint64_t start = native_renderer::nowUs();
            Target t;
            makeTarget(t, 1, 1, true);
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glViewport(0, 0, 1, 1);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_STENCIL_TEST);
            GLuint vbo = 0;
            glGenBuffers(1, &vbo);
            glBindBuffer(GL_ARRAY_BUFFER, vbo);
            const std::vector<uint8_t> zeros(3u * sizeof(native_renderer::SkinVertex), 0);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(zeros.size()), zeros.data(), GL_STATIC_DRAW);
            struct BlendState
            {
                bool on, mask;
                GLenum rgbEq, rgbSrc, rgbDst, aSrc, aDst;
            };
            // setBlend (with and without keepAlpha), quad()'s blends, the shadow volumes'.
            const BlendState blends[] = {
                {false, true, GL_FUNC_ADD, GL_ONE, GL_ZERO, GL_ONE, GL_ZERO},
                {true, true, GL_FUNC_ADD, GL_ONE, GL_ZERO, GL_ZERO, GL_ONE},
                {true, true, GL_FUNC_ADD, GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO},
                {true, true, GL_FUNC_ADD, GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE},
                {true, true, GL_FUNC_REVERSE_SUBTRACT, GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO},
                {true, true, GL_FUNC_REVERSE_SUBTRACT, GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE},
                {true, true, GL_FUNC_ADD, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO},
                {true, true, GL_FUNC_ADD, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE},
                {true, true, GL_FUNC_ADD, GL_ONE, GL_ONE, GL_ZERO, GL_ONE},
                {true, true, GL_FUNC_ADD, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE},
                {true, false, GL_FUNC_ADD, GL_ZERO, GL_ONE, GL_ZERO, GL_ONE},
            };
            uint32_t draws = 0;
            for (int which = 0; which < 14; ++which)
            {
                const GLuint p = which == 0 ? mainProgram : (which == 1 ? skinProgram : quadPrograms[which - 2]);
                if (!p)
                    continue;
                glUseProgram(p);
                const bool skinned = which == 1, quadMode = which >= 2;
                const GLsizei stride = skinned ? sizeof(native_renderer::SkinVertex) : sizeof(native_renderer::Vertex);
                for (GLuint i = 0; i < 6; ++i)
                {
                    const bool used = quadMode ? i == 0 : (i < 4 || skinned);
                    if (!used)
                    {
                        glDisableVertexAttribArray(i);
                        continue;
                    }
                    glEnableVertexAttribArray(i);
                    if (quadMode)
                        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
                    else if (i == 2)
                        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(native_renderer::Vertex, r)));
                    else
                        glVertexAttribPointer(i, i == 3 ? 2 : 3, GL_FLOAT, GL_FALSE, stride,
                                              reinterpret_cast<const void *>(i == 0 ? offsetof(native_renderer::Vertex, x)
                                                                             : i == 1 ? offsetof(native_renderer::Vertex, nx)
                                                                             : i == 3 ? offsetof(native_renderer::Vertex, u)
                                                                             : i == 4 ? offsetof(native_renderer::SkinVertex, bone)
                                                                                      : offsetof(native_renderer::SkinVertex, weight)));
                }
                for (const BlendState &b : blends)
                {
                    if (b.on)
                    {
                        glEnable(GL_BLEND);
                        glBlendEquationSeparate(b.rgbEq, GL_FUNC_ADD);
                        glBlendFuncSeparate(b.rgbSrc, b.rgbDst, b.aSrc, b.aDst);
                    }
                    else
                        glDisable(GL_BLEND);
                    const GLboolean m = b.mask ? GL_TRUE : GL_FALSE;
                    glColorMask(m, m, m, m);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    ++draws;
                }
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            }
            glFinish();
            glDisable(GL_BLEND);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            boundFbo = boundProgram = ~0u;
            glDeleteBuffers(1, &vbo);
            glDeleteFramebuffers(1, &t.fbo);
            glDeleteTextures(1, &t.texture);
            if (t.depth)
                glDeleteTextures(1, &t.depth);
            std::fprintf(stderr, "[native:gl] shaders warmed: %u draws (14 programs x %u blend states) in %.1f ms\n", draws,
                         static_cast<unsigned>(sizeof(blends) / sizeof(blends[0])), (native_renderer::nowUs() - start) / 1000.0);
        }
#endif

#if defined(PS2X_NATIVE_VITA)
        // Vita3K: what the GPU draws into a texture never reaches the memory
        // the CPU reads (Vita3K keeps render targets on the host GPU); on the
        // console it does once the GPU is done. A small target cleared to a
        // colour, waited for and read back: not that colour, an emulator
        // (native_renderer::inEmulator; the mid-frame redraw's "only in
        // Vita3K"). SOTC_EMULATOR=0/1 says it instead.
        void probeEmulator()
        {
            if (const char *e = std::getenv("SOTC_EMULATOR"))
            {
                native_renderer::detail::setInEmulator(std::atoi(e) != 0);
                return;
            }
            Target t;
            makeTarget(t, 16, 16, false);
            glBindTexture(GL_TEXTURE_2D, t.texture);
            auto *pixels = static_cast<uint8_t *>(vglGetTexDataPointer(GL_TEXTURE_2D));
            if (!pixels)
                return;
            std::memset(pixels, 0, 16u * 16u * 4u);
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glViewport(0, 0, 16, 16);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glFinish();
            uint32_t matching = 0;
            for (uint32_t i = 0; i < 16u * 16u; ++i)
                matching += pixels[i * 4u] > 200u && pixels[i * 4u + 1u] < 50u && pixels[i * 4u + 2u] > 200u ? 1u : 0u;
            const bool emulator = matching < 16u * 16u / 2u;
            native_renderer::detail::setInEmulator(emulator);
            std::fprintf(stderr, "[native:gl] render target read back: %u of 256 pixels drawn: %s\n", matching,
                         emulator ? "an emulator (Vita3K)" : "the console");
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            boundFbo = ~0u;
            glDeleteFramebuffers(1, &t.fbo);
            glDeleteTextures(1, &t.texture);
        }
#endif

        static GLuint newTexture(uint32_t w, uint32_t h, bool linear, GLenum format = GL_RGBA)
        {
            GLuint t = 0;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
#if defined(__ANDROID__)
            const GLenum internalFormat = format == GL_RED ? GL_R8 : GL_RGBA;
            if (format == GL_RED)
            {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
            }
#else
            constexpr GLenum internalFormat = GL_RGBA;
#endif
            glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, format, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return t;
        }

        static void destroyTarget(Target &t)
        {
            if (t.fbo)
                glDeleteFramebuffers(1, &t.fbo);
            if (t.texture)
                glDeleteTextures(1, &t.texture);
            if (t.depth)
                glDeleteTextures(1, &t.depth);
            t = Target{};
        }

        static bool makeTarget(Target &t, uint32_t w, uint32_t h, bool depth, GLuint sharedDepth = 0, GLenum format = GL_RGBA)
        {
            destroyTarget(t);
            t.width = w;
            t.height = h;
            t.texture = newTexture(w, h, true, format);
            glGenFramebuffers(1, &t.fbo);
#if defined(__ANDROID__)
            if (!t.texture || !t.fbo)
                return false;
#endif
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
#if !defined(PS2X_NATIVE_VITA)
            if (depth)
            {
                // Depth = 1 - 0.1 / w, read back by the bloom mask and the depth of field.
                glGenTextures(1, &t.depth);
                glBindTexture(GL_TEXTURE_2D, t.depth);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH32F_STENCIL8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_DEPTH_STENCIL,
                             GL_FLOAT_32_UNSIGNED_INT_24_8_REV, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
            if (depth || sharedDepth)
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, depth ? t.depth : sharedDepth, 0);
            if ((depth && !t.depth) || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            {
                std::cerr << "[native:gl] incomplete framebuffer " << w << "x" << h << std::endl;
                return false;
            }
#else
            (void)depth; // vitaGL gives every framebuffer its depth and stencil
            (void)sharedDepth;
#endif
            return true;
        }

#if !defined(PS2X_NATIVE_VITA)
        static bool resizeEffectTarget(Target &target, uint32_t size, bool depth)
        {
            if (target.texture && target.width == size)
                return true;
            Target candidate;
            if (!makeTarget(candidate, size, size, depth))
            {
                destroyTarget(candidate);
                return false;
            }
            destroyTarget(target);
            target = candidate;
            return true;
        }
#endif

#if defined(__ANDROID__)
        static constexpr uint64_t kTargetRetryFrames = 120;

        bool ensureAndroidTarget(Target &t, uint32_t w, uint32_t h, bool depth = false, GLuint sharedDepth = 0, GLenum format = GL_RGBA)
        {
            if (t.fbo && t.width == w && t.height == h)
                return true;
            if (t.width == w && t.height == h && arenaFrame < t.retryFrame)
                return false;
            // Allocation changes the GL bindings even when the FBO is incomplete.
            glActiveTexture(GL_TEXTURE0);
            const bool allocated = makeTarget(t, w, h, depth, sharedDepth, format);
            boundFbo = ~0u;
            if (!allocated)
            {
                destroyTarget(t);
                t.width = w;
                t.height = h;
                t.retryFrame = arenaFrame + kTargetRetryFrames;
            }
            return allocated;
        }
#endif

        bool ensureTargets(uint32_t w, uint32_t h)
        {
            if (color.texture && width == w && height == h)
                return true;
#if defined(__ANDROID__)
            // Release FBOs that reference the old scene depth before replacing it.
            destroyTarget(background);
            destroyTarget(shadowMask);
            destroyTarget(snapshot);
            for (Target &t : prefix)
                destroyTarget(t);
            for (Target &t : bloomTex)
                destroyTarget(t);
            destroyTarget(previous);
            previousReady = false;
            if (colorPlain.fbo)
                glDeleteFramebuffers(1, &colorPlain.fbo);
            colorPlain = {};
            if (!ensureAndroidTarget(color, w, h, true))
                return false;
            gsBloomHistory = false;
#else
            // A size the GPU cannot hold (its memory) lowers the render
            // scale from the next frame on.
            if (!makeTarget(color, w, h, true) || !makeTarget(background, w, h, true))
                native_renderer::detail::noteRenderTargetFailure(w, h);
            makeTarget(snapshot, w, h, false);
            makeTarget(shadowMask, w, h, false);
            if (!makeTarget(previous, w, h, false))
                destroyTarget(previous);
            previousReady = false;
#endif
            if (native_renderer::detail::presentHook())
                for (Target &t : shownFrame)
                    makeTarget(t, w, h, false);
#if !defined(__ANDROID__)
            makeTarget(glowLayer, w, h, false);
            for (int i = 0; i < 4; ++i)
                makeTarget(glowSmall[i], i == 0 ? 256u : (i == 1 ? 128u : 64u), i == 0 ? 256u : (i == 1 ? 128u : 64u), false);
            makeTarget(backgroundSmall, 256, 256, false);
#if defined(PS2X_NATIVE_VITA)
            // Full size on the Vita: the 256 x 256 targets drawn mid-frame
            // did not hold there (the refraction copy came out white).
            makeTarget(reflection, w, h, true);
#endif
            makeTarget(refraction, 256, 256, false);
            for (Target &t : hazeSmall)
                if (t.texture) makeTarget(t, 256, 256, false);
            for (Target &t : prefix)
                if (t.texture)
                    makeTarget(t, w, h, true);
            makeTarget(refractionHalf, 128, 128, false);
            for (Target &t : bloomTex)
                makeTarget(t, std::max(w / 4u, 1u), std::max(h / 4u, 1u), false);
#if !defined(PS2X_NATIVE_VITA)
            for (int i = 0; i < 7; ++i)
            {
                const uint32_t size = (i == 0 || i == 6) ? 256u : ((i == 1 || i == 5) ? 128u : 64u);
                makeTarget(gsBloom[i], size, size, false);
            }
            gsBloomHistory = false;
#endif
#endif
            if (colorPlain.fbo)
                glDeleteFramebuffers(1, &colorPlain.fbo);
            colorPlain = Target{};
            colorPlain.texture = color.texture;
            colorPlain.width = w;
            colorPlain.height = h;
            glGenFramebuffers(1, &colorPlain.fbo);
#if defined(__ANDROID__)
            if (colorPlain.fbo)
            {
                glBindFramebuffer(GL_FRAMEBUFFER, colorPlain.fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color.texture, 0);
            }
            if (!colorPlain.fbo || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            {
                if (colorPlain.fbo)
                    glDeleteFramebuffers(1, &colorPlain.fbo);
                colorPlain = {};
                destroyTarget(color);
                color.width = w;
                color.height = h;
                color.retryFrame = arenaFrame + kTargetRetryFrames;
                return false;
            }
#else
            glBindFramebuffer(GL_FRAMEBUFFER, colorPlain.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color.texture, 0);
#if !defined(PS2X_NATIVE_VITA)
            // The shadow mask pass tests the main picture's stencil.
            glBindFramebuffer(GL_FRAMEBUFFER, shadowMask.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, color.depth, 0);
            // Layer 8 drawn apart on the picture's depth.
            glBindFramebuffer(GL_FRAMEBUFFER, glowLayer.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, color.depth, 0);
#endif
#endif
            bloomHistory = false;
            width = w;
            height = h;
            return true;
        }

#ifdef PS2X_NATIVE_GL_SHARED
        bool publishShared(uint32_t w, uint32_t h)
        {
#if defined(__ANDROID__) || (defined(_WIN32) && !defined(__linux__))
            const auto reusable = [](GLsync sampled) {
                if (!sampled) return true;
                const GLenum status = glClientWaitSync(sampled, 0, 0);
                return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED;
            };
#endif
#if defined(_WIN32) && !defined(__linux__)
            static const bool useSpare = [] {
                const char *value = std::getenv("SOTC_GL_SHARED_SPARE");
                return !value || std::strcmp(value, "0") != 0;
            }();
            static const bool traceSpare = std::getenv("SOTC_PRESENT_STALL_TRACE") != nullptr;
            const bool inspectFence = (useSpare || traceSpare) && desktop_video::focusedOpenGlVsync();
#endif
            int index = -1;
#if defined(__ANDROID__)
            std::array<int, std::tuple_size_v<decltype(sharedSlots)>> available;
            size_t availableCount = 0;
            {
                const std::lock_guard lock(output.mutex);
                for (size_t i = 0; i < sharedSlots.size(); ++i)
                    if (static_cast<int>(i) != sharedLatest && !sharedSlots[i].leased)
                        available[availableCount++] = static_cast<int>(i);
            }
            if (availableCount == 0)
                return false;

            // Android only leases the latest picture. The remaining free
            // slots belong to the producer until it publishes again, so a
            // driver fence query need not hold up the window's next acquire.
            index = available[0];
            if (!reusable(sharedSlots[index].sampled))
            {
                for (size_t i = 1; i < availableCount; ++i)
                {
                    const auto &spare = sharedSlots[available[i]];
                    if (reusable(spare.sampled))
                    {
                        index = available[i];
                        if (spare.target.width == w && spare.target.height == h)
                            break;
                    }
                }
            }
#else
#if defined(_WIN32) && !defined(__linux__)
            bool preferredPending = false;
            bool keepLastFrame = false;
            int readySpare = -1;
#endif
            {
                const std::lock_guard lock(output.mutex);
                for (size_t i = 0; i < sharedSlots.size(); ++i)
                    if (static_cast<int>(i) != sharedLatest && !sharedSlots[i].leased)
                    {
                        if (index < 0 || sharedSlots[i].revision < sharedSlots[index].revision)
                            index = static_cast<int>(i);
                        if (!bufferPresentation)
                            break;
                    }
#if defined(_WIN32) && !defined(__linux__)
                // A pending sampling fence can serialize the next frame with
                // the window context. Reuse a free slot only once its reader
                // has finished.
                if (inspectFence && index >= 0 && !reusable(sharedSlots[index].sampled))
                {
                    const int spare = native_renderer::detail::readySharedSpare(sharedSlots, sharedLatest, index,
                                                                               w, h, reusable);
                    preferredPending = true;
                    readySpare = spare;
                    if (useSpare)
                    {
                        index = spare;
                        // None of the retired slots can be reused without
                        // waiting for the VSync window. Keep the last picture
                        // and let the simulation submit its next frame.
                        keepLastFrame = index < 0 && sharedLatest >= 0;
                    }
                }
#endif
                if (index >= 0)
                    sharedSlots[index].revision = 0; // unavailable before its resources change
            }
#if defined(_WIN32) && !defined(__linux__)
            if (traceSpare && inspectFence && (index >= 0 || keepLastFrame))
            {
                ++sharedFenceSamples;
                sharedFencePending += preferredPending;
                sharedFenceSpares += readySpare >= 0;
                const uint64_t now = native_renderer::nowUs();
                if (now >= nextSharedFenceTrace)
                {
                    std::fprintf(stderr, "[present-fence] t=%.3f samples=%u pending=%u readySpares=%u usedSpares=%u\n",
                                 glfwGetTime(), sharedFenceSamples, sharedFencePending, sharedFenceSpares,
                                 useSpare ? sharedFenceSpares : 0);
                    sharedFenceSamples = sharedFencePending = sharedFenceSpares = 0;
                    nextSharedFenceTrace = now + 1000000u;
                }
            }
            if (keepLastFrame)
                return true;
#endif
            if (index < 0)
                return false;
#endif

            auto &slot = sharedSlots[index];
            if (slot.ready)
                glDeleteSync(std::exchange(slot.ready, nullptr));
            if (slot.sampled)
            {
                glWaitSync(slot.sampled, 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(std::exchange(slot.sampled, nullptr));
            }
            auto &target = slot.target;
            if (target.width != w || target.height != h)
            {
                if (!makeTarget(target, w, h, false))
                {
                    sharePresentation = false;
                    return false;
                }
                // The PS2's CRTC shows only RGB. Keep the stored alpha for
                // diagnostic reads, and make the window's sampling opaque.
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
            }

            glBindFramebuffer(GL_READ_FRAMEBUFFER, colorPlain.fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.fbo);
            // Match the top-row-first upload used by the other window path.
            glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);

            slot.ready = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (!slot.ready)
            {
                sharePresentation = false;
                return false;
            }
            glFlush(); // the window context can now wait for this fence
            {
                const std::lock_guard lock(output.mutex);
                sharedLatest = index;
                output.width = w;
                output.height = h;
                slot.revision = ++output.revision;
                slot.view = view;
                if (bufferPresentation)
                    slot.publishedAt = native_renderer::nowUs();
            }
            sharedFramePublished.notify_one();
            return true;
        }

#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
        // Let the GPU hold one frame besides the one it draws. A scene it cannot
        // keep up with would otherwise fill the driver's queue: the window always
        // waits for the newest picture, so it would show one frame for each queue.
        void waitForGpu()
        {
            static const bool enabled = [] {
                const char *value = std::getenv("SOTC_GL_FRAME_QUEUE");
                return !value || std::strcmp(value, "0") != 0;
            }();
            if (!enabled)
                return;
            GLsync &oldest = frameFences[frameFenceIndex];
            if (oldest)
            {
                // Bounded, so a lost device cannot hang the worker here.
                glClientWaitSync(oldest, GL_SYNC_FLUSH_COMMANDS_BIT, 500000000u);
                glDeleteSync(std::exchange(oldest, nullptr));
            }
        }

        void fenceFrame()
        {
            GLsync &newest = frameFences[frameFenceIndex];
            if (newest)
                glDeleteSync(newest);
            newest = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            frameFenceIndex = (frameFenceIndex + 1u) % frameFences.size();
        }

        std::array<GLsync, 2> frameFences{};
        size_t frameFenceIndex = 0;
#endif

        void captureSharedPixels()
        {
            // Called on the render worker with output.mutex held. This reads
            // the published slot even if a state restore resized the scene.
            const Target &target = sharedSlots[sharedLatest].target;
            output.pixels.resize(static_cast<size_t>(target.width) * target.height * 4u);
            glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
#if defined(__ANDROID__)
            const bool measureReadback = native_renderer::detail::androidFrameStatsEnabled();
            const uint64_t start = measureReadback ? native_renderer::nowUs() : 0u;
#endif
            glReadPixels(0, 0, target.width, target.height, GL_RGBA, GL_UNSIGNED_BYTE, output.pixels.data());
#if defined(__ANDROID__)
            if (measureReadback)
            {
                ++readbacks;
                readbackUs += native_renderer::nowUs() - start;
            }
#endif
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            boundFbo = ~0u;
            pixelRevision = output.revision;
        }

        void destroySharedFrames()
        {
            for (auto &slot : sharedSlots)
            {
                if (slot.ready)
                    glDeleteSync(slot.ready);
                if (slot.sampled)
                {
                    glWaitSync(slot.sampled, 0, GL_TIMEOUT_IGNORED);
                    glDeleteSync(slot.sampled);
                }
                destroyTarget(slot.target);
            }
            for (GLsync &fence : frameFences)
                if (fence)
                    glDeleteSync(std::exchange(fence, nullptr));
            // The context will be detached immediately after this.
            glFlush();
        }
#endif

        bool captureHistory(std::vector<uint8_t> &out, std::string &error)
        {
#if defined(_WIN32) || defined(__linux__)
            native_renderer::detail::HistoryState state;
            state.width = width; state.height = height;
            state.bloom = bloomHistory; state.gsBloom = gsBloomHistory;
            if (!previousReady || native_renderer::detail::historyStateBytes(width, height, bloomHistory, gsBloomHistory) >
                                     native_renderer::detail::HistoryStateLimit - 64u)
            { error = "Native temporal histories are not ready or exceed the 32 MiB state budget."; return false; }
            // Called only by GlBackend's synchronous RenderThread command.
            // Save all transfer state, including PBOs: a pointer must mean a
            // CPU address here even if the preceding render used a PBO.
            GLint framebuffer = 0, readBuffer = 0, alignment = 0, rowLength = 0, skipRows = 0, skipPixels = 0, buffer = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer); glGetIntegerv(GL_READ_BUFFER, &readBuffer);
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment); glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows); glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &buffer);
            struct RestoreReadState {
                GLint framebuffer, readBuffer, alignment, rowLength, skipRows, skipPixels, buffer;
                ~RestoreReadState() {
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer); glReadBuffer(readBuffer);
                    glPixelStorei(GL_PACK_ALIGNMENT, alignment); glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
                    glPixelStorei(GL_PACK_SKIP_ROWS, skipRows); glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
                }
            } restore{framebuffer, readBuffer, alignment, rowLength, skipRows, skipPixels, buffer};
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0); glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
            glFinish();
            auto read = [&](const Target &target, uint32_t w, uint32_t h, std::vector<uint8_t> &pixels) {
                if (!target.fbo || target.width != w || target.height != h) {
                    error = "Native temporal target dimensions do not match."; return false;
                }
                pixels.resize(size_t(w) * h * 4u);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, target.fbo); glReadBuffer(GL_COLOR_ATTACHMENT0);
                if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    error = "Native temporal framebuffer is incomplete."; return false;
                }
                glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                if (glGetError() != GL_NO_ERROR) { error = "Native temporal history readback failed."; return false; }
                return true;
            };
            if (!read(previous, width, height, state.previous) ||
                (bloomHistory && !read(bloomTex[2], std::max(width / 4u, 1u), std::max(height / 4u, 1u), state.bloomPixels)) ||
                (gsBloomHistory && !read(gsBloom[4], 64, 64, state.gsBloomPixels))) return false;
            ps2state::Writer writer(out, error, native_renderer::detail::HistoryStateLimit);
            return native_renderer::detail::historyStateCodec(writer, state);
#else
            (void)out; error = "Temporal history snapshots are unavailable on this platform."; return false;
#endif
        }

        bool restoreHistory(const native_renderer::detail::HistoryState &state, std::string &error)
        {
#if defined(_WIN32) || defined(__linux__)
            GLint framebuffer = 0, readFramebuffer = 0, texture = 0, alignment = 0, rowLength = 0, skipRows = 0, skipPixels = 0, buffer = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture); glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength); glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipRows);
            glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipPixels); glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer);
            struct RestoreWriteState {
                GLint framebuffer, readFramebuffer, texture, alignment, rowLength, skipRows, skipPixels, buffer;
                ~RestoreWriteState() {
                    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer); glBindFramebuffer(GL_READ_FRAMEBUFFER, readFramebuffer);
                    glBindTexture(GL_TEXTURE_2D, texture); glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength); glPixelStorei(GL_UNPACK_SKIP_ROWS, skipRows);
                    glPixelStorei(GL_UNPACK_SKIP_PIXELS, skipPixels); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
                }
            } restore{framebuffer, readFramebuffer, texture, alignment, rowLength, skipRows, skipPixels, buffer};
            Target staged[3]{};
            struct DeleteTargets {
                Target *targets;
                ~DeleteTargets() { for (int i = 0; i < 3; ++i) {
                    if (targets[i].fbo) glDeleteFramebuffers(1, &targets[i].fbo);
                    if (targets[i].texture) glDeleteTextures(1, &targets[i].texture);
                    if (targets[i].depth) glDeleteTextures(1, &targets[i].depth);
                } }
            } cleanup{staged};
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
            auto upload = [&](Target &target, uint32_t w, uint32_t h, const std::vector<uint8_t> &pixels) {
                makeTarget(target, w, h, false);
                if (!target.texture || !target.fbo || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    error = "Cannot allocate native temporal history targets."; return false;
                }
                glBindTexture(GL_TEXTURE_2D, target.texture);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                if (glGetError() != GL_NO_ERROR) { error = "Native temporal history upload failed."; return false; }
                return true;
            };
            // Validate and allocate every replacement before swapping any
            // authoritative history. Object names are never read from disk.
            if (!upload(staged[0], state.width, state.height, state.previous) ||
                (state.bloom && !upload(staged[1], std::max(state.width / 4u, 1u), std::max(state.height / 4u, 1u), state.bloomPixels)) ||
                (state.gsBloom && !upload(staged[2], 64, 64, state.gsBloomPixels))) return false;
            // Resizing can delete and reuse scene target names. On a same-size
            // restore, keep the bindings to objects that survive the swap.
            if (!color.texture || width != state.width || height != state.height)
            {
                restore.framebuffer = restore.readFramebuffer = restore.texture = 0;
                boundFbo = boundProgram = ~0u;
                cache = {};
            }
            if (!ensureTargets(state.width, state.height) || glGetError() != GL_NO_ERROR)
            { error = "Cannot prepare native state dimensions."; return false; }
            std::swap(previous, staged[0]);
            previousReady = true;
            if (state.bloom) std::swap(bloomTex[2], staged[1]);
            if (state.gsBloom) std::swap(gsBloom[4], staged[2]);
            for (const Target &replaced : staged)
            {
                if (static_cast<GLuint>(restore.framebuffer) == replaced.fbo)
                    restore.framebuffer = 0;
                if (static_cast<GLuint>(restore.readFramebuffer) == replaced.fbo)
                    restore.readFramebuffer = 0;
                if (static_cast<GLuint>(restore.texture) == replaced.texture)
                    restore.texture = 0;
            }
            bloomHistory = state.bloom; gsBloomHistory = state.gsBloom;
            boundFbo = boundProgram = ~0u; cache = {};
#ifdef PS2X_NATIVE_GL_SHARED
            if (bufferPresentation)
            {
                const std::lock_guard lock(output.mutex);
                bufferedAfter = output.revision;
            }
#endif
            return true;
#else
            (void)state; error = "Temporal history snapshots are unavailable on this platform."; return false;
#endif
        }

        // Blending as the Metal pipelines set it (alpha: source kept), or
        // with the destination's alpha kept (keepAlpha: the Vita bloom's mask
        // lives there; blending, not glColorMask, which vitaGL did not hold).
        static void setBlend(native_renderer::Blend blend, bool keepAlpha = false)
        {
            const GLenum alphaSrc = keepAlpha ? GL_ZERO : GL_ONE, alphaDst = keepAlpha ? GL_ONE : GL_ZERO;
            switch (blend)
            {
            case native_renderer::Blend::Opaque:
                if (!keepAlpha)
                {
                    glDisable(GL_BLEND);
                    return;
                }
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);
                return;
            case native_renderer::Blend::Additive:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, alphaSrc, alphaDst);
                return;
            case native_renderer::Blend::Subtract:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, alphaSrc, alphaDst);
                return;
            default:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, alphaSrc, alphaDst);
                return;
            }
        }

        void bindTarget(const Target &t)
        {
            if (t.fbo == boundFbo)
                return;
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glViewport(0, 0, static_cast<GLsizei>(t.width), static_cast<GLsizei>(t.height));
            boundFbo = t.fbo;
            ++stats.targets;
#if defined(__ANDROID__)
            ++calls.targets;
#endif
        }

#if defined(__ANDROID__)
        void discardDepthStencil(const Target &target)
        {
            bindTarget(target);
            constexpr GLenum attachment = GL_DEPTH_STENCIL_ATTACHMENT;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
        }
#endif

        static void bindTexture(int unit, GLuint texture)
        {
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, texture);
        }

        // A full-screen pass into `target` with the quad program in `mode`.
        enum class QuadBlend
        {
            None,
            Add,        // Cs + Cd, alpha kept
            Over,       // Cs x As + Cd x (1 - As), alpha kept
            Darken,     // Cd x (1 - As)
        };
        void quad(const Target &target, int mode, QuadBlend blend, const float a[4] = nullptr, const float b[4] = nullptr,
                  const float quadParams[4] = nullptr, bool corners = false)
        {
            bindTarget(target);
            useQuad(mode);
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE); // vitaGL still writes depth with the test off (GXM: always pass)
            glDisable(GL_CULL_FACE);
            switch (blend)
            {
            case QuadBlend::None:
                glDisable(GL_BLEND);
                break;
            case QuadBlend::Add:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
                break;
            case QuadBlend::Over:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                break;
            case QuadBlend::Darken:
                glEnable(GL_BLEND);
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                break;
            }
#if defined(PS2X_NATIVE_VITA)
            glUniform1f(uniform(false, "uMode"), static_cast<float>(mode));
#else
            glUniform1i(uniform(false, "uMode"), mode);
#endif
            const float zero[4] = {0, 0, 0, 0};
            glUniform4fv(uniform(false, "uA"), 1, a ? a : zero);
            glUniform4fv(uniform(false, "uB"), 1, b ? b : zero);
            glUniform4fv(uniform(false, "uQuad"), 1, quadParams ? quadParams : zero);
#if PS2X_GL_MESH_VAO
            bindGlobalVao();
#endif
            glBindBuffer(GL_ARRAY_BUFFER, corners ? blurBuffer : quadBuffer);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            for (GLuint i = 1; i < 4; ++i)
                glDisableVertexAttribArray(i);
            glDrawArrays(GL_TRIANGLES, 0, corners ? 6 : 3);
#if defined(__ANDROID__)
            ++calls.quads;
#endif
        }

#if defined(PS2X_NATIVE_GL_DESKTOP)
        void drawPalSolarFlare()
        {
            if (!solarInitialized)
            {
                solarInitialized = true;
                solarProgram = program(kSolarVertex, kSolarFragment, {"aPos", "aColor"});
                if (solarProgram)
                {
                    useProgram(solarProgram);
                    const auto at = [&](const char *name) { return glGetUniformLocation(solarProgram, name); };
                    glUniform1i(at("uSrc"), 0);
                    glUniform1i(at("uDepth"), 2);
                    solarUniforms = {at("uPass"), at("uSize"), at("uRect"), at("uUV"), at("uTint"), at("uZ"), at("uScale")};
                    glGenBuffers(1, &solarBuffer);
                }
            }
            if (!solarProgram)
                return;

            const auto &flare = solarFlare;
            if (solarMask.width != flare.drawWidth || solarMask.height != flare.drawHeight || !solarMask.texture)
            {
                boundFbo = ~0u; // makeTarget binds the framebuffer directly
                solarHistoryValid = false;
                if (!makeTarget(solarMask, flare.drawWidth, flare.drawHeight, false))
                {
                    destroyTarget(solarMask);
                    return;
                }
            }
            if (!solarHistory.texture)
            {
                boundFbo = ~0u;
                if (!makeTarget(solarHistory, 64, 64, false))
                {
                    destroyTarget(solarHistory);
                    return;
                }
            }

            useProgram(solarProgram);
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            glDisable(GL_STENCIL_TEST);
            glDisable(GL_CULL_FACE);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glEnableVertexAttribArray(0);
            for (GLuint i = 2; i < 4; ++i)
                glDisableVertexAttribArray(i);
            const auto clear = [&](const Target &target) {
                bindTarget(target);
                glClearColor(0.0f, 0.0f, 0.0f, 128.0f / 255.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            };
            const auto &u = solarUniforms;
            clear(solarMask);
            bindTexture(2, color.depth);
            glUniform1i(u.pass, 0);
            glUniform2f(u.size, static_cast<float>(flare.drawWidth), static_cast<float>(flare.drawHeight));
            glUniform3f(u.z, static_cast<float>(flare.z), flare.zA, flare.zB);
            glEnable(GL_BLEND);
            glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ZERO);
            glBindBuffer(GL_ARRAY_BUFFER, solarBuffer);
            glBufferData(GL_ARRAY_BUFFER, sizeof(flare.vertices), flare.vertices.data(), GL_STREAM_DRAW);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(PalSolarFlare::Vertex), nullptr);
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(PalSolarFlare::Vertex),
                                  reinterpret_cast<void *>(offsetof(PalSolarFlare::Vertex, color)));
            for (uint32_t i = 0; i < PalSolarFlare::fanCount; ++i)
                glDrawArrays(GL_TRIANGLE_FAN, i * PalSolarFlare::fanVertices, PalSolarFlare::fanVertices);

            glDisableVertexAttribArray(1);
            glBindBuffer(GL_ARRAY_BUFFER, blurBuffer);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            const auto sprite = [&](uint32_t index, const Target &src, const Target &dst, int pass) {
                bindTarget(dst);
                bindTexture(0, src.texture);
                const auto &s = flare.sprites[index];
                const bool composite = index == PalSolarFlare::Composite;
                const uint32_t dw = composite ? flare.drawWidth : dst.width;
                const uint32_t dh = composite ? flare.drawHeight : dst.height;
                glUniform1i(u.pass, pass);
                glUniform1f(u.scale, composite ? flare.strength : 1.0f);
                glUniform2f(u.size, static_cast<float>(dw), static_cast<float>(dh));
                glUniform4f(u.rect, s.rect[0] + dw / 2.0f, s.rect[1] + dh / 2.0f, s.rect[2], s.rect[3]);
                glUniform4fv(u.uv, 1, s.uv.data());
                glUniform4fv(u.tint, 1, s.color.data());
                if (pass == 1)
                    glDisable(GL_BLEND);
                else
                {
                    glEnable(GL_BLEND);
                    glBlendFuncSeparate(GL_ONE, GL_ONE, composite ? GL_ZERO : GL_ONE, composite ? GL_ONE : GL_ZERO);
                }
                glDrawArrays(GL_TRIANGLES, 0, 6);
            };
            using S = PalSolarFlare;
            clear(gsBloom[0]); sprite(S::Reduce256, solarMask, gsBloom[0], 1);
            clear(gsBloom[1]); sprite(S::Reduce128, gsBloom[0], gsBloom[1], 1);
            clear(gsBloom[2]); sprite(S::Reduce64, gsBloom[1], gsBloom[2], 1);

            // The guest adds the previous 64 x 64 target before writing the
            // next feedback frame. The composite enlarges the reduced image.
            if (flare.spriteMask & (1u << S::ApplyHistory))
            {
                if (solarHistoryValid)
                    sprite(S::ApplyHistory, solarHistory, gsBloom[2], 3);
                clear(solarHistory);
                sprite(S::BlurBase, gsBloom[2], solarHistory, 1);
                for (uint32_t i = S::BlurFirst; i <= S::BlurLast; ++i)
                    sprite(i, gsBloom[2], solarHistory, 2);
            }
            else if (!solarHistoryValid)
                clear(solarHistory);
            for (uint32_t i = S::ZoomFirst; i <= S::ZoomLast; ++i)
                sprite(i, gsBloom[2], solarHistory, 4);
            solarHistoryValid = true;

            clear(gsBloom[5]); sprite(S::Enlarge128, gsBloom[2], gsBloom[5], 1);
            clear(gsBloom[6]); sprite(S::Enlarge256, gsBloom[5], gsBloom[6], 1);
            sprite(S::Composite, gsBloom[6], colorPlain, 3);
        }
#endif

        // Bilinear copy between two colour targets.
        void copy(const Target &from, const Target &to)
        {
            bindTexture(0, from.texture);
            quad(to, 0, QuadBlend::None);
        }

        bool snapshotColor()
        {
#if defined(__ANDROID__)
            if (!ensureAndroidTarget(snapshot, width, height))
                return false;
#endif
            copy(color, snapshot);
            return true;
        }

        void blur(int rounds, float spreadGrow = 0.0f)
        {
            const float lw = static_cast<float>(bloomTex[0].width), lh = static_cast<float>(bloomTex[0].height);
            for (int i = 0; i < rounds; ++i)
            {
                const float spread = 1.0f + spreadGrow * static_cast<float>(i);
                const float k = spread * static_cast<float>(width) / 512.0f; // PS2 pixels: the texture grows with the render scale
                const float h[4] = {k / lw, 0, 0, 0}, v[4] = {0, k / lh, 0, 0};
                bindTexture(0, bloomTex[0].texture);
                quad(bloomTex[1], 1, QuadBlend::None, h);
                bindTexture(0, bloomTex[1].texture);
                quad(bloomTex[0], 1, QuadBlend::None, v);
            }
        }

        void render(uint32_t w, uint32_t h, bool timed);

#if !defined(PS2X_NATIVE_VITA)
        const float *alphaSkinPalette(const Draw &d, uint32_t count)
        {
            if (count < 4)
                return nullptr;
            const size_t at = static_cast<size_t>(d.state.skinPalette - 1u) * 4u;
            if (at > palettes.size() || count * 4u > palettes.size() - at)
                return nullptr;
            const float *palette = palettes.data() + at;
            return std::all_of(palette, palette + count * 4, [](float v) { return validAlphaInput(v); }) ? palette : nullptr;
        }

        AlphaBounds alphaTriangleBounds(const Mesh &m, const Draw &d, uint32_t tri, const float *palette, uint32_t paletteCount,
                                        double padX, double padY)
        {
            AlphaBounds bounds;
            for (uint32_t i = tri * 3u; i < tri * 3u + 3u; ++i)
            {
                AlphaBounds v;
                if (m.dynamic)
                {
                    const size_t index = static_cast<size_t>(m.firstIndex) + i;
                    const size_t vertex = m.indexed ? (index < indexArena.size() ? indexArena.data()[index] : arena.size())
                                                   : static_cast<size_t>(m.first) + i;
                    if (vertex >= arena.size())
                        return {};
                    const auto &p = arena.data()[vertex];
                    v = projectAlphaPosition({p.x, p.y, p.z}, nullptr, d, nullptr, 0, padX, padY);
                }
                else if (m.skinned)
                {
                    const uint32_t vertex = m.alphaIndices[i];
                    if (vertex >= m.alphaSkinPositions.size())
                        return {};
                    auto &cached = alphaVertexBounds[vertex];
                    if (!cached.computed)
                    {
                        const auto &p = m.alphaSkinPositions[vertex];
                        cached = projectAlphaPosition(p.position, &p, d, palette, paletteCount, padX, padY);
                        cached.computed = true;
                    }
                    v = cached;
                }
                else
                    v = projectAlphaPosition(m.alphaPositions[i], nullptr, d, nullptr, 0, padX, padY);
                if (!v.valid)
                    return {};
                if (!bounds.valid)
                    bounds = v;
                else if (bounds.behindNear != v.behindNear)
                    return {}; // crossing the near plane still needs GPU clipping
                else
                {
                    bounds.left = std::min(bounds.left, v.left);
                    bounds.right = std::max(bounds.right, v.right);
                    bounds.bottom = std::min(bounds.bottom, v.bottom);
                    bounds.top = std::max(bounds.top, v.top);
                }
            }
            return bounds;
        }
#endif

        // A mesh's triangles: the list as it is, or the indexed one's
        // indices (the frame's index buffer, bound with the frame's
        // vertices: the indices count from the start of the arena).
#if PS2X_GL_MESH_VAO
        void bindVao(GLuint v)
        {
            if (v == boundVao)
                return;
            glBindVertexArray(v);
            boundVao = v;
#if defined(__ANDROID__)
            ++calls.vaos;
#endif
        }
        // Quads, uploads and other passes use the shared vertex array.
        void bindGlobalVao() { bindVao(vao); }
        static void setMeshAttributes(bool skinned)
        {
            const GLsizei stride = skinned ? sizeof(native_renderer::SkinVertex) : sizeof(native_renderer::Vertex);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(native_renderer::Vertex, x)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(native_renderer::Vertex, nx)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(native_renderer::Vertex, r)));
            glEnableVertexAttribArray(3);
            glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(native_renderer::Vertex, u)));
            for (GLuint i = 4; i < 6; ++i)
            {
                if (!skinned)
                {
                    glDisableVertexAttribArray(i);
                    continue;
                }
                glEnableVertexAttribArray(i);
                glVertexAttribPointer(i, 3, GL_FLOAT, GL_FALSE, stride,
                                      reinterpret_cast<const void *>(i == 4 ? offsetof(native_renderer::SkinVertex, bone) : offsetof(native_renderer::SkinVertex, weight)));
            }
        }
        // The mesh's vertex array: its own for a kept mesh, the frame
        // arena's for a dynamic one. Made the first time it is drawn.
        void bindMeshVertices(const Mesh &mesh)
        {
#if PS2X_GL_MESH_POOL
            if (mesh.page)
            {
                MeshPage &p = meshPages[mesh.page - 1u];
                if (!p.vao)
                {
                    glGenVertexArrays(1, &p.vao);
                    bindVao(p.vao);
                    glBindBuffer(GL_ARRAY_BUFFER, p.buffer);
                    setMeshAttributes(false);
                }
                bindVao(p.vao);
                return;
            }
#endif
            GLuint &v = mesh.dynamic ? arenaVaos[arenaIndex][mesh.skinned ? 1 : 0] : mesh.vao;
            if (v)
            {
                bindVao(v);
                return;
            }
            if (mesh.dynamic && !arenaBuffers[arenaIndex])
                glGenBuffers(1, &arenaBuffers[arenaIndex]); // the array keeps this buffer's name
            glGenVertexArrays(1, &v);
            bindVao(v);
            glBindBuffer(GL_ARRAY_BUFFER, mesh.dynamic ? arenaBuffers[arenaIndex] : mesh.buffer);
            setMeshAttributes(mesh.skinned);
            if (!mesh.dynamic && mesh.indexed)
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.indexBuffer);
        }
#endif

        void bindMeshIndices(const Mesh &mesh)
        {
#if PS2X_GL_MESH_VAO
            bindMeshVertices(mesh);
            // A kept mesh's vertex array holds its index buffer.
            if (mesh.indexed && mesh.dynamic)
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffers[arenaIndex]);
#else
            if (mesh.indexed)
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.dynamic ? indexBuffers[arenaIndex] : mesh.indexBuffer);
#endif
        }

        void drawMesh(const Mesh &mesh, GLint firstVertex)
        {
            bindMeshIndices(mesh);
            drawMeshRange(mesh, firstVertex, 0u, mesh.count);
        }

        // Caller binds this mesh's EBO once; range draws and alpha-phase
        // uniforms/masks do not change that binding.
        void drawMeshRange(const Mesh &mesh, GLint firstVertex, uint32_t from, uint32_t count)
        {
#if PS2X_GL_MESH_VAO
            bindMeshVertices(mesh); // a quad between may have bound the shared array
#endif
#if defined(__ANDROID__)
            ++calls.meshDraws;
#endif
            if (!mesh.indexed)
            {
                glDrawArrays(GL_TRIANGLES, firstVertex + static_cast<GLint>(from), static_cast<GLsizei>(count));
                return;
            }
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(count), GL_UNSIGNED_INT,
                           reinterpret_cast<const void *>(static_cast<uintptr_t>((mesh.dynamic ? mesh.firstIndex : 0u) + from) * sizeof(uint32_t)));
        }
    };

    // Ids hash a model's or a texture's content: when the game loads another
    // area into the same memory, the old ones are never asked for again (the
    // title's demo filled the Vita's 160 MB in ~12 min). What no frame drew for
    // ~30 s goes; drawn again, the frontend uploads it anew (hasMesh false).
    void Renderer::evictUnused()
    {
#if defined(PS2X_NATIVE_VITA)
        static const bool texLog = true;
#else
        static const bool texLog = std::getenv("SOTC_GL_TEX_LOG") != nullptr;
#endif
        if (texLog && arenaFrame % 300 == 0)
        {
            uint64_t textureBytes = 0;
            for (const auto &t : textures)
                textureBytes += t.second.bytes;
            std::fprintf(stderr, "[gl:tex] frame %llu missing draws %llu uploads %llu gl errors %llu (last 0x%x) textures %zu (%.1f MB)\n",
                         (unsigned long long)arenaFrame, (unsigned long long)texStats.missing, (unsigned long long)texStats.uploads,
                         (unsigned long long)texStats.errors, texStats.lastError, textures.size(), textureBytes / 1048576.0);
            texStats.missing = texStats.uploads = texStats.errors = 0;
        }
        constexpr uint64_t kEvery = 256, kUnused = 1800;
        static const bool log = std::getenv("SOTC_GL_CACHE_LOG") != nullptr;
        if (log && arenaFrame % 600 == 0)
        {
            uint64_t meshBytes = 0, textureBytes = 0;
            for (const auto &m : meshes)
                meshBytes += m.second.bytes;
            for (const auto &t : textures)
                textureBytes += t.second.bytes;
            std::fprintf(stderr, "[gl:cache] frame %llu meshes %zu (%.1f MB) textures %zu (%.1f MB) arena %zu\n", (unsigned long long)arenaFrame,
                         meshes.size(), meshBytes / 1048576.0, textures.size(), textureBytes / 1048576.0, arena.size());
        }
        if (arenaFrame % kEvery != 0 || arenaFrame < kUnused)
            return;
        // Per-frame meshes only: the game thread never asks for them by id
        // (hasMesh), a later frame that makes one again makes it anew. The
        // kept meshes and the textures go at a hand-over (GlBackend::evictKept),
        // where the game thread's list of what is here changes with them.
        const uint64_t before = arenaFrame - kUnused;
        for (auto it = meshes.begin(); it != meshes.end();)
        {
            const Mesh &m = it->second;
            if (m.dynamic && m.frame < before)
            {
                if (m.buffer)
                    glDeleteBuffers(1, &m.buffer);
                if (m.indexBuffer)
                    glDeleteBuffers(1, &m.indexBuffer);
#if PS2X_GL_MESH_VAO
                releaseVao(m);
#endif
                forget(m);
                it = meshes.erase(it);
            }
            else
                ++it;
        }
    }

    void Renderer::uploadMesh(uint64_t id, const native_renderer::Vertex *vertices, uint32_t count)
    {
        Mesh &mesh = meshes[id];
        forget(mesh);
#if PS2X_GL_MESH_VAO
        bindGlobalVao();
        releaseVao(mesh); // the layout may change (plain or skinned)
#endif
        mesh.used = arenaFrame;
        mesh.dynamic = mesh.indexed = mesh.skinned = false;
#if PS2X_GL_MESH_POOL
        releasePooled(mesh);
        uint32_t page = 0, first = 0;
        if (poolAllocate(count, page, first))
        {
            if (mesh.buffer)
                deadBuffers.push_back(mesh.buffer); // its own buffer from before
            if (mesh.indexBuffer)
                deadBuffers.push_back(mesh.indexBuffer);
            mesh.indexBuffer = 0;
            mesh.page = page + 1u;
            mesh.first = first;
            mesh.buffer = meshPages[page].buffer;
            glBindBuffer(GL_ARRAY_BUFFER, mesh.buffer);
            glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(first) * sizeof(native_renderer::Vertex),
                            static_cast<GLsizeiptr>(count) * sizeof(native_renderer::Vertex), vertices);
        }
        else
#endif
        {
            if (!mesh.buffer)
                glGenBuffers(1, &mesh.buffer);
            glBindBuffer(GL_ARRAY_BUFFER, mesh.buffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * sizeof(native_renderer::Vertex)), vertices, GL_STATIC_DRAW);
        }
        mesh.count = count;
        meshAlphaBounds(mesh, count, [&](uint32_t i) {
            return std::array<uint8_t, 2>{vertices[i].a, vertices[i].a};
        });
        mesh.bytes = static_cast<uint64_t>(count) * sizeof(native_renderer::Vertex)
                   + mesh.triangleAlpha.capacity() * sizeof(mesh.triangleAlpha[0]);
#if !defined(PS2X_NATIVE_VITA)
        mesh.clearAlphaPositions();
        if (alphaBatching() && count >= 3u)
        {
            try
            {
                mesh.alphaPositions.resize(count);
                std::transform(vertices, vertices + count, mesh.alphaPositions.begin(), [](const native_renderer::Vertex &v) {
                    return AlphaPosition{v.x, v.y, v.z};
                });
            }
            catch (const std::bad_alloc &)
            {
                mesh.clearAlphaPositions();
            }
        }
        mesh.bytes += mesh.alphaPositionBytes();
#endif
        meshBytes += mesh.bytes;
        cache.buffer = ~0u;
    }

    void Renderer::uploadSkinned(uint64_t id, const native_renderer::SkinVertex *vertices, uint32_t count, const uint32_t *indices, uint32_t indexCount)
    {
        Mesh &mesh = meshes[id];
        forget(mesh);
#if PS2X_GL_MESH_VAO
        bindGlobalVao();
        releaseVao(mesh); // the layout may change (plain or skinned)
#endif
        mesh.used = arenaFrame;
#if PS2X_GL_MESH_POOL
        releasePooled(mesh); // its own buffers below
#endif
        mesh.dynamic = false;
        mesh.skinned = true;
        mesh.indexed = true;
        if (!mesh.buffer)
            glGenBuffers(1, &mesh.buffer);
        if (!mesh.indexBuffer)
            glGenBuffers(1, &mesh.indexBuffer);
        glBindBuffer(GL_ARRAY_BUFFER, mesh.buffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * sizeof(native_renderer::SkinVertex)), vertices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.indexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indexCount * sizeof(uint32_t)), indices, GL_STATIC_DRAW);
        mesh.count = indexCount;
        meshAlphaBounds(mesh, indexCount, [&](uint32_t i) {
            const uint32_t v = indices[i];
            return v < count ? std::array<uint8_t, 2>{vertices[v].a, vertices[v].a}
                             : std::array<uint8_t, 2>{0, 255};
        });
        mesh.bytes = static_cast<uint64_t>(count) * sizeof(native_renderer::SkinVertex) + static_cast<uint64_t>(indexCount) * 4u
                   + mesh.triangleAlpha.capacity() * sizeof(mesh.triangleAlpha[0]);
#if !defined(PS2X_NATIVE_VITA)
        mesh.clearAlphaPositions();
        if (alphaBatching() && indexCount >= 3u)
        {
            try
            {
                mesh.alphaSkinPositions.resize(count);
                std::transform(vertices, vertices + count, mesh.alphaSkinPositions.begin(), [](const native_renderer::SkinVertex &v) {
                    return AlphaSkinPosition{{v.x, v.y, v.z}, {v.bone[0], v.bone[1], v.bone[2]}, {v.weight[0], v.weight[1], v.weight[2]}};
                });
                mesh.alphaIndices.assign(indices, indices + indexCount);
            }
            catch (const std::bad_alloc &)
            {
                mesh.clearAlphaPositions();
            }
        }
        mesh.bytes += mesh.alphaPositionBytes();
#endif
        meshBytes += mesh.bytes;
        skinnedBytes += mesh.bytes;
        cache.buffer = ~0u;
    }

    void Renderer::uploadTexture(uint64_t key, uint32_t width, uint32_t height, const uint8_t *rgba, uint32_t levels)
    {
        levels = std::max(1u, levels);
        Texture &t = textures[key];
        forget(t);
        ++texStats.uploads;
        t.used = arenaFrame;
#if defined(__ANDROID__)
        t.bytes = 0;
#else
        t.bytes = static_cast<uint64_t>(width) * height * 4u * (levels > 1u ? 4u : 3u) / 3u;
#endif
        if (!t.name)
            glGenTextures(1, &t.name);
        // Locals: through the texture's fields the compiler has to store both
        // after every pixel, and cannot take sixteen at a time.
        uint8_t alphaMin = 255, alphaMax = 0;
        glBindTexture(GL_TEXTURE_2D, t.name);
        for (uint32_t level = 0, w = width, h = height; level < levels; ++level)
        {
            const size_t levelBytes = static_cast<size_t>(w) * h * 4u;
            for (size_t i = 0u; i < levelBytes; i += 4u)
            {
                const uint8_t alpha = rgba[i + 3u];
                alphaMin = alpha < alphaMin ? alpha : alphaMin;
                alphaMax = alpha > alphaMax ? alpha : alphaMax;
            }
            glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level), GL_RGBA, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, rgba);
            if (const GLenum e = glGetError(); e != GL_NO_ERROR)
            {
                ++texStats.errors;
                texStats.lastError = e;
            }
            rgba += levelBytes;
#if defined(__ANDROID__)
            t.bytes += levelBytes;
#endif
            w = std::max(1u, w / 2u);
            h = std::max(1u, h / 2u);
        }
        t.alphaMin = alphaMin;
        t.alphaMax = alphaMax;
        textureBytes += t.bytes;
#if !defined(PS2X_NATIVE_VITA)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels - 1u));
#else
        t.inHeap = inHostHeap(vglGetTexDataPointer(GL_TEXTURE_2D));
        if (t.inHeap)
            textureHeapBytes += t.bytes;
#endif
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1u ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        t.clamp = 0;
        // A reused GL texture keeps its anisotropy across glTexImage2D.
        // Invalidate an anisotropic sampler so a change back to trilinear
        // is applied even when the image was just uploaded again.
        t.filter = t.filter >= 3u ? ~0u : 2u;
        t.levels = levels;
        cache.texture = ~0u;
    }

    void Renderer::applyUploadList(std::vector<Upload> &list)
    {
        for (const Upload &u : list)
        {
            switch (u.kind)
            {
            case Upload::MeshKind:
                uploadMesh(u.id, reinterpret_cast<const native_renderer::Vertex *>(u.bytes.data()), u.count);
                break;
            case Upload::SkinnedKind:
                uploadSkinned(u.id, reinterpret_cast<const native_renderer::SkinVertex *>(u.bytes.data()), u.count, u.indices.data(),
                              static_cast<uint32_t>(u.indices.size()));
                break;
            case Upload::TextureKind:
                uploadTexture(u.id, u.width, u.height, u.bytes.data(), u.levels);
                break;
            }
        }
        list.clear();
    }

    // The frame's GL work before its draws, in the order the game thread
    // asked for it: what eviction let go, the uploads, the per-frame meshes.
    void Renderer::applyUploads()
    {
#if PS2X_GL_MESH_VAO
        bindGlobalVao(); // index buffer binds below must not land in a mesh's array
        if (!deadVaos.empty())
        {
            glDeleteVertexArrays(static_cast<GLsizei>(deadVaos.size()), deadVaos.data());
            deadVaos.clear();
        }
#endif
        if (!deadBuffers.empty())
            glDeleteBuffers(static_cast<GLsizei>(deadBuffers.size()), deadBuffers.data());
#if PS2X_GL_MESH_POOL
        freeDeadRanges();
#endif
        if (!deadTextures.empty())
            glDeleteTextures(static_cast<GLsizei>(deadTextures.size()), deadTextures.data());
        deadBuffers.clear();
        deadTextures.clear();
        applyUploadList(uploads);
        for (const FrameMesh &f : frameMeshes)
        {
            Mesh &mesh = meshes[f.id];
#if PS2X_GL_MESH_VAO
            releaseVao(mesh);
#endif
#if PS2X_GL_MESH_POOL
            releasePooled(mesh); // its vertices are in the arena now
#endif
            mesh.dynamic = true;
            mesh.frame = arenaFrame;
            mesh.first = f.first;
            mesh.skinned = false;
            mesh.indexed = f.indexed;
            mesh.firstIndex = f.firstIndex;
            mesh.count = f.count;
            const uint64_t oldAlphaBytes = mesh.triangleAlpha.capacity() * sizeof(mesh.triangleAlpha[0]);
            meshBytes -= oldAlphaBytes;
            mesh.bytes -= oldAlphaBytes;
#if !defined(PS2X_NATIVE_VITA)
            const uint64_t oldPositionBytes = mesh.alphaPositionBytes();
            meshBytes -= oldPositionBytes;
            mesh.bytes -= oldPositionBytes;
            if (oldPositionBytes)
                mesh.clearAlphaPositions();
#endif
            meshAlphaBounds(mesh, f.count, [&](uint32_t i) {
                const size_t offset = static_cast<size_t>(f.firstIndex) + i;
                const size_t vertex = f.indexed ? (offset < indexArena.size() ? indexArena.data()[offset] : arena.size())
                                               : static_cast<size_t>(f.first) + i;
                return vertex < arena.size() ? std::array<uint8_t, 2>{arena.data()[vertex].a, arena.data()[vertex].a}
                                             : std::array<uint8_t, 2>{0, 255};
            });
            const uint64_t alphaBytes = mesh.triangleAlpha.capacity() * sizeof(mesh.triangleAlpha[0]);
            meshBytes += alphaBytes;
            mesh.bytes += alphaBytes;
        }
        frameMeshes.clear();
    }

    void Renderer::render(uint32_t w, uint32_t h, bool timed)
    {
#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
        waitForGpu();
#endif
        if (!ensureTargets(w, h))
            return;
        uint32_t alphaSplitTriangles = 0, alphaRangeDraws = 0, alphaDepthDraws = 0, alphaCulledTriangles = 0;
        boundFbo = boundProgram = ~0u;
#if defined(PS2X_NATIVE_GL_DESKTOP)
        if (solarFlare.resetHistory)
            solarHistoryValid = false;
        if (solarHistoryValid && solarFlare.fadeHistory && !solarFlare.enabled)
        {
            const float fade[4] = {8.0f / 128.0f, 0, 0, 0};
            glDisable(GL_STENCIL_TEST);
            quad(solarHistory, 5, QuadBlend::Darken, fade);
        }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
        static const bool waterCopyTrace = std::getenv("SOTC_WATER_COPY_TRACE") != nullptr;
        waterCopyTraceActive = waterCopyTrace && waterCopyTraceFrames < 240u &&
            std::any_of(draws.begin(), draws.end(), [](const Draw &d) { return d.state.screenCopy && d.state.order == 19u; });
        waterCopyTraceDraws = 0;
        if (waterCopyTraceActive) ++waterCopyTraceFrames;
#endif
#if PS2X_GL_MESH_VAO
        bindGlobalVao();
#endif
        if (!arena.empty())
        {
            // One upload for every dynamic mesh of the frame (in place of one
            // buffer allocated and filled per mesh: 100-250 a frame).
            arenaIndex = (arenaIndex + 1) % 3;
            if (!arenaBuffers[arenaIndex])
                glGenBuffers(1, &arenaBuffers[arenaIndex]);
            glBindBuffer(GL_ARRAY_BUFFER, arenaBuffers[arenaIndex]);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(arena.size() * sizeof(native_renderer::Vertex)), arena.data(), GL_STREAM_DRAW);
            if (!indexArena.empty())
            {
                if (!indexBuffers[arenaIndex])
                    glGenBuffers(1, &indexBuffers[arenaIndex]);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffers[arenaIndex]);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indexArena.size() * sizeof(uint32_t)), indexArena.data(), GL_STREAM_DRAW);
            }
        }
        drawOrder.clear();
        drawOrder.reserve(draws.size());
        for (size_t i = 0; i < draws.size(); ++i)
            drawOrder.push_back((static_cast<uint64_t>(draws[i].state.order) << 32) | i);
        std::sort(drawOrder.begin(), drawOrder.end());
#if defined(__ANDROID__)
        // Only the separate glow layer requires full-size RGBA scratch
        // during geometry.
        const auto ensureLayerScratch = [&] { return ensureAndroidTarget(background, w, h, false, color.depth); };
        Target &glowTarget = background;
        const bool fogOn = fog.enabled && fog.width > 0.0f && ensureAndroidTarget(backgroundSmall, 256u, 256u);
#else
        Target &glowTarget = glowLayer;
        Target &shadowTarget = shadowMask;
        const bool fogOn = fog.enabled && fog.width > 0.0f;
#endif
#if defined(PS2X_NATIVE_VITA)
        constexpr float kMaxFilter = 2.0f;
#else
        constexpr float kMaxFilter = 6.0f;
#endif
        const auto frameFilter = static_cast<uint32_t>(std::clamp(native_renderer::tuning().textureFilter + 0.5f, 0.0f, kMaxFilter));
        bool haveMirror = false;
        bool haveRefraction = false;
        std::vector<uint32_t> screenCopyOrders;
        for (const Draw &d : draws)
        {
            haveMirror |= d.state.reflectionSource;
            haveRefraction |= d.state.refractionSample;
            if (d.state.screenCopy)
                screenCopyOrders.push_back(d.state.order);
        }
        // The copy schedule and the effect draws must use the same choices
        // throughout a frame, including when the user changes the menu live.
        const auto copySource = [&](float option) {
            const int source = static_cast<int>(option + 0.5f);
            // A new target has no previous frame. Use the current picture's
            // regular reduced copy until the history has been written.
            return source == 2 && !previousReady ? 0 : source;
        };
        const int waterFrom = copySource(native_renderer::tuning().waterSource);
        const int hazeFrom = copySource(native_renderer::tuning().hazeSource);
        bool enhancedWater = false;
#if !defined(PS2X_NATIVE_VITA)
        const auto detail = static_cast<unsigned>(std::clamp(native_renderer::tuning().effectDetail + 0.5f, 0.0f, 2.0f));
        const uint32_t effectSize = 256u << detail;
        if (haveMirror && !resizeEffectTarget(reflection, effectSize, true))
            haveMirror = resizeEffectTarget(reflection, 256u, true);
#if defined(__ANDROID__)
        if (detail > 0 && haveRefraction && waterFrom == 0)
            enhancedWater = ensureAndroidTarget(waterRefraction, effectSize, effectSize) &&
                            ensureAndroidTarget(waterRefractionHalf, effectSize / 2u, effectSize / 2u);
        // Keep a successful half of the chain if the other attachment failed.
        // The reduced path is used until both targets are complete.
        if (detail == 0 || waterFrom != 0)
#else
        if (detail > 0 && haveRefraction && waterFrom == 0)
            enhancedWater = resizeEffectTarget(waterRefraction, effectSize, false) &&
                            resizeEffectTarget(waterRefractionHalf, effectSize / 2u, false);
        if ((!enhancedWater && haveRefraction) || detail == 0 || waterFrom != 0)
#endif
        {
            destroyTarget(waterRefraction);
            destroyTarget(waterRefractionHalf);
        }
#endif
#if defined(PS2X_NATIVE_VITA)
        // The soft path draws a separate mask that must test the picture's
        // stencil; vitaGL framebuffers cannot share it, so the mask covered
        // everything (the horizon vanished with shadows on): darken in place.
        constexpr bool hardShadows = true;
#else
        static const bool hardShadows = std::getenv("SOTC_SHADOW_HARD") != nullptr;
#endif
        // What the water (textured 3) and the heat haze (4) read when the
        // mid-frame redraw made them their own copies (0: the usual sources).
        GLuint waterSource = 0;
        std::unordered_map<uint32_t, GLuint> hazeSourceTextures;
        uint32_t softOrder = 0;
        float softAmount = 0.0f;
        if (!hardShadows)
            for (const Draw &d : draws)
                if (d.state.shadowVolume)
                {
                    softOrder = std::max(softOrder, d.state.order + 1u);
                    softAmount = d.state.shadow;
                }
        static const char *legacyBlur = std::getenv("SOTC_SHADOW_BLUR");
#if defined(__ANDROID__)
        const auto ensureGlowScratch = [&](size_t count) {
            constexpr uint32_t sizes[] = {256u, 128u, 64u, 64u};
            for (size_t i = 0; i < count; ++i)
                if (!ensureAndroidTarget(glowSmall[i], sizes[i], sizes[i]))
                    return false;
            return true;
        };
        const auto ensureLegacyBloom = [&](size_t count) {
            for (size_t i = 0; i < count; ++i)
                if (!ensureAndroidTarget(bloomTex[i], std::max(w / 4u, 1u), std::max(h / 4u, 1u)))
                    return false;
            return true;
        };
        const bool glowOn = glow.enabled && ensureLayerScratch() &&
            ensureGlowScratch(1u + static_cast<size_t>(std::clamp(glow.rounds, 0, 3)));
        // The shadow pass writes a binary mask. Reuse RGBA if glow has
        // already needed it, or store only the mask's red channel.
        const bool softShadows = softOrder != 0 && (legacyBlur ? ensureLegacyBloom(2) : ensureGlowScratch(2)) &&
            (background.fbo || ensureAndroidTarget(shadowMask, w, h, false, color.depth, GL_RED) || ensureLayerScratch());
        if (background.fbo && shadowMask.texture)
            destroyTarget(shadowMask);
        const Target &shadowTarget = background.fbo ? background : shadowMask;
#else
        const bool softShadows = softOrder != 0;
        [[maybe_unused]] const bool glowOn = glow.enabled;
#endif
        static const bool bgFog = std::getenv("SOTC_NATIVE_BGFOG") != nullptr;
#if defined(PS2X_NATIVE_VITA) || defined(__ANDROID__)
        const bool backdropPass = fogOn;
        constexpr bool reuseBackdrop = false;
#else
        // Layer 1 has its own depth range, including with the fog effect off.
        const bool backdropPass = fogOn || std::any_of(draws.begin(), draws.end(), [](const Draw &draw) {
            return draw.state.background && !draw.state.reflectionSource;
        });
#endif
        const bool showBackdrop = backdropPass && (!fogOn || native_renderer::tuning().skyImage);
#if !defined(PS2X_NATIVE_VITA) && !defined(__ANDROID__)
        const bool reuseBackdrop = showBackdrop;
#endif
#if defined(__ANDROID__)
        // Use the existing scratch when available so the backdrop reduction
        // reads a separate texture from the one the main pass clears.
        Target &backdropTarget = background.fbo ? background : color;
#else
        Target &backdropTarget = reuseBackdrop ? color : background;
#endif

        auto pass = [&](Target &target, bool backgroundOnly, uint32_t fromOrder = 0, uint32_t toOrder = ~0u, bool load = false, bool mirror = false,
                        bool apart = false)
        {
            bindTarget(target);
#if defined(__ANDROID__)
            if (&target == &background || (&target == &color && !load))
                bindTexture(0, 0); // the last pass may have sampled the output texture
#endif
            if (apart) // a layer of its own over the picture's depth: colour cleared to nothing
            {
                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            if (!load)
            {
                if (mirror) // reflectionBegin clears with alpha 0x80
                    glClearColor(fog.colour[0], fog.colour[1], fog.colour[2], 1.0f);
                else if (backgroundOnly || !fogOn || showBackdrop)
                    glClearColor(fog.clearColour[0], fog.clearColour[1], fog.clearColour[2], 1.0f);
                else
                    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
#if defined(PS2X_NATIVE_VITA) || defined(__ANDROID__)
                glClearDepthf(1.0f);
#else
                glClearDepth(1.0);
#endif
                glClearStencil(0);
                glDepthMask(GL_TRUE);
                glStencilMask(0xFF);
                const bool mainTarget = reuseBackdrop && &target == &color;
                if (mainTarget)
                    bindTexture(0, 0); // the backdrop copy may have bound this colour attachment
                const bool keepBackdrop = mainTarget && !backgroundOnly;
                glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | (keepBackdrop ? 0 : GL_COLOR_BUFFER_BIT));
            }
            glDisable(GL_CULL_FACE);
            if (!mirror && !backgroundOnly && !load && showBackdrop && !(reuseBackdrop && &target == &color))
            {
                glDisable(GL_STENCIL_TEST);
#if defined(PS2X_NATIVE_VITA) || defined(__ANDROID__)
                bindTexture(0, backgroundSmall.texture);
#else
                // A prefix replay into a separate target still needs the backdrop.
                bindTexture(0, backdropTarget.texture);
#endif
                quad(target, fogOn ? 0 : 13, QuadBlend::None);
            }
            // The old backdrop copy forced alpha to 1. Keep the cleared alpha
            // while drawing layer 1 directly into the scene, for the same result.
            const bool writeAlpha = !fogOn || !backgroundOnly || !reuseBackdrop;
            if (!writeAlpha)
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
            useProgram(mainProgram);
            if (!backgroundOnly)
                bindTexture(1, backgroundSmall.texture);
            if (!mirror)
            {
                bindTexture(2, reflection.texture);
                bindTexture(3, refraction.texture);
            }
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_LEQUAL); // as the GS's GEQUAL (and far pixels round to the clear value 1.0 in the Vita's depth buffer)
            glDepthMask(GL_TRUE);
            glDisable(GL_STENCIL_TEST);
            uint32_t shadowOrder = 0;
            float shadowAmount = 0.0f;
            int logicalDepthMask = -1; // backdrops inherit the requested mask, even after a colour-only draw
            auto resolveShadows = [&]
            {
                if (!shadowAmount)
                    return;
                if (softShadows)
                {
                    shadowAmount = 0.0f;
                    return;
                }
                // Darken where the count is not 0, and clear it.
                glEnable(GL_STENCIL_TEST);
                glStencilFunc(GL_NOTEQUAL, 0, 0xFF);
                glStencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
                const float a[4] = {shadowAmount, 0, 0, 0};
                quad(target, 5, QuadBlend::Darken, a);
                glDisable(GL_STENCIL_TEST);
                useProgram(mainProgram);
                // quad() turned the depth test off: the rest of the pass needs
                // it (without it, everything after layer 7 covered the scene).
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(GL_LEQUAL);
                glDepthMask(GL_TRUE);
                shadowAmount = 0.0f;
                cache.blend = cache.depthTest = cache.depthMask = logicalDepthMask = -1;
                cache.buffer = cache.texture = ~0u;
            };
            cache.blend = cache.depthTest = cache.depthMask = -1;
            cache.buffer = cache.texture = ~0u;
            // Keys are sorted by layer and then submission index. Visit only
            // this pass's layers while preserving the original order within each layer.
            auto first = std::lower_bound(drawOrder.begin(), drawOrder.end(), uint64_t{fromOrder} << 32);
            const auto last = std::lower_bound(first, drawOrder.end(), uint64_t{toOrder} << 32);
#if defined(__ANDROID__)
            const Draw *previousDraw = nullptr;
#endif
            for (; first != last; ++first)
            {
                const uint64_t key = *first;
                const Draw &d = draws[static_cast<size_t>(key & 0xFFFFFFFFu)];
                if (backgroundOnly && !d.state.background)
                    continue;
                if (mirror != d.state.reflectionSource)
                    continue;
                if (d.state.reflectionSample && !haveMirror)
                    continue;
                if (d.state.previousFrame && !previousReady)
                    continue;
                if (!backgroundOnly && backdropPass && d.state.background)
                    continue;
                if (shadowAmount && d.state.order > shadowOrder)
                    resolveShadows();
                auto mesh = meshes.find(d.mesh);
                if (mesh == meshes.end() || mesh->second.count == 0)
                    continue;
                mesh->second.used = arenaFrame;
#if defined(__ANDROID__)
                ++calls.records;
                if (previousDraw)
                {
                    calls.joinable += sameDrawSetup(*previousDraw, d);
                    calls.sameMatrix += std::memcmp(previousDraw->clip, d.clip, sizeof(d.clip)) == 0;
                }
                previousDraw = &d;
#endif
                bindTarget(target);
                const bool skinned = mesh->second.skinned;
                if (skinned && (!skinProgram || !d.state.skinPalette))
                    continue;
                const bool stencilOnly = shadowClipLocation >= 0 && d.state.shadowVolume && !skinned;
                useProgram(stencilOnly ? shadowVolumeProgram : (skinned ? skinProgram : mainProgram));
#if !defined(PS2X_NATIVE_VITA)
                const float noAlphaTest[4] = {};
#endif
                if (skinned)
                {
                    // The draw's palette (skinProgram keeps the last one sent).
                    const uint64_t key = (arenaFrame << 32) | (static_cast<uint64_t>(d.state.skinPalette) << 8) | std::min(d.state.skinPaletteCount, 255u);
                    const size_t from = static_cast<size_t>(d.state.skinPalette - 1u) * 4u;
                    const uint32_t count = std::min(d.state.skinPaletteCount, native_renderer::kSkinPaletteQwords);
                    if (key != skinPaletteSent && from + count * 4u <= palettes.size())
                    {
                        glUniform4fv(skinPaletteLocation, static_cast<GLsizei>(count), palettes.data() + from);
                        skinPaletteSent = key;
                    }
                }
                static const bool checkArena = std::getenv("SOTC_GL_ARENA_LOG") != nullptr;
                if (checkArena && mesh->second.dynamic && mesh->second.frame != arenaFrame)
                {
                    static int n = 0;
                    if (n++ < 20)
                        std::fprintf(stderr, "[arena] mesh %016llx drawn in arena %llu, uploaded in %llu (order %u)\n", (unsigned long long)d.mesh,
                                     (unsigned long long)arenaFrame, (unsigned long long)mesh->second.frame, d.state.order);
                }
                const GLsizei stride = skinned ? sizeof(native_renderer::SkinVertex) : sizeof(native_renderer::Vertex);
                // A dynamic mesh is a range of the frame's buffer: its start goes
                // to glDrawArrays (vitaGL keeps a pointer offset in GXM's 16-bit
                // attribute offset: past 64 KB it read garbage).
                const size_t base = 0u;
#if PS2X_GL_MESH_POOL
                const GLint firstVertex = mesh->second.dynamic || mesh->second.page ? static_cast<GLint>(mesh->second.first) : 0;
#else
                const GLint firstVertex = mesh->second.dynamic ? static_cast<GLint>(mesh->second.first) : 0;
#endif
                const GLuint vertexBuffer = mesh->second.dynamic ? arenaBuffers[arenaIndex] : mesh->second.buffer;
#if PS2X_GL_MESH_VAO
                (void)base;
                (void)stride;
                bindMeshVertices(mesh->second);
                cache.buffer = vertexBuffer;
#else
                if (vertexBuffer != cache.buffer) // the frame's dynamic meshes share one buffer: set once
                {
                    cache.buffer = vertexBuffer;
                    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
                    glEnableVertexAttribArray(0);
                    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(base + offsetof(native_renderer::Vertex, x)));
                    glEnableVertexAttribArray(1);
                    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(base + offsetof(native_renderer::Vertex, nx)));
                    glEnableVertexAttribArray(2);
                    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, stride, reinterpret_cast<const void *>(base + offsetof(native_renderer::Vertex, r)));
                    glEnableVertexAttribArray(3);
                    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(base + offsetof(native_renderer::Vertex, u)));
                    for (GLuint i = 4; i < 6; ++i)
                    {
                        if (!skinned)
                        {
                            glDisableVertexAttribArray(i);
                            continue;
                        }
                        glEnableVertexAttribArray(i);
                        glVertexAttribPointer(i, 3, GL_FLOAT, GL_FALSE, stride,
                                              reinterpret_cast<const void *>(i == 4 ? offsetof(native_renderer::SkinVertex, bone) : offsetof(native_renderer::SkinVertex, weight)));
                    }
                }
#endif
                if (stencilOnly)
                    glUniform4fv(shadowClipLocation, 4, d.clip);
                else
                {
                    uniform4(uClip, d.clip, 4);
                    if (d.state.lit || d.state.fresnel) // read by the vertex program only then
                    {
                        uniform4(uDirections, d.state.light, 4);
                        uniform4(uColours, d.state.light + 16, 4);
                    }
                }
                if (d.state.shadowVolume)
                {
                    if (backgroundOnly)
                        continue;
                    if (!stencilOnly)
                    {
#if !defined(PS2X_NATIVE_VITA)
                        uniform4(uAlphaTest, noAlphaTest, 1);
#endif
                        const float misc[4] = {0, 1, 0, 0}, none[4] = {0, 0, 0, 0};
                        uniform4(uMisc, misc, 1);
                        const float vertexParams[4] = {native_renderer::detail::kDefaultNearClip, 0, 0, 0};
                        uniform4(uFogB, vertexParams, 1);
                        uniform4(uFogC, none, 1);
                        uniform4(uFogA, none, 1);
                        uniform4(uFogColour, none, 1);
                        uniform4(uDebug, none, 1);
                    }
                    // The count where the faces pass the depth test: front +1, back -1.
                    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
#if defined(PS2X_NATIVE_VITA)
                    // vitaGL bakes the colour mask into the fragment program's
                    // blend info, which did not hold (the volumes were painted
                    // over the horizon): blend so the colour cannot change too.
                    glEnable(GL_BLEND);
                    glBlendEquation(GL_FUNC_ADD);
                    glBlendFunc(GL_ZERO, GL_ONE);
#endif
                    glDepthMask(GL_FALSE);
                    glEnable(GL_DEPTH_TEST);
                    glDepthFunc(GL_LEQUAL); // as the GS's GEQUAL (and far pixels round to the clear value 1.0 in the Vita's depth buffer)
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                    glStencilFuncSeparate(GL_FRONT_AND_BACK, GL_ALWAYS, 0, 0xFF);
                    glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
                    glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
#if defined(__ANDROID__)
                    if (hasDepthClamp)
                        glEnable(kGlesDepthClamp);
                    else if (!stencilOnly) // that program clamps by itself
                        glUniform1i(shadowDepthLocation, GL_TRUE);
#elif !defined(PS2X_NATIVE_VITA)
                    glEnable(GL_DEPTH_CLAMP); // the GS does not cut at the near plane
#endif
                    drawMesh(mesh->second, firstVertex);
#if defined(__ANDROID__)
                    if (hasDepthClamp)
                        glDisable(kGlesDepthClamp);
                    else if (!stencilOnly)
                        glUniform1i(shadowDepthLocation, GL_FALSE);
#elif !defined(PS2X_NATIVE_VITA)
                    glDisable(GL_DEPTH_CLAMP);
#endif
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    glDisable(GL_STENCIL_TEST);
                    shadowOrder = d.state.order;
                    shadowAmount = d.state.shadow;
                    cache.blend = cache.depthTest = cache.depthMask = logicalDepthMask = -1;
                    continue;
                }
                if (static_cast<int>(d.state.blend) != cache.blend)
                {
                    setBlend(d.state.blend, keepAlpha);
                    cache.blend = static_cast<int>(d.state.blend);
                }
                // The depth function is always LEQUAL here (the GS's GEQUAL: a
                // surface drawn again in place passes); test and writes vary.
                // The GS tests layer 1 in the backdrop, then clears Z before the world.
                // Keep the depth-free path when there is no separate backdrop pass.
                const bool depthBackdrop = backgroundOnly && d.state.background && !d.state.screen;
                const bool depthFree = d.state.screen || (d.state.background && !depthBackdrop);
                const int depthTest = !depthFree || d.state.screenDepthTest;
                const int depthMask = d.state.screenDepthTest ? 0
                                      : depthFree ? logicalDepthMask
                                               : (d.state.overlay || (d.state.blend == native_renderer::Blend::Additive && !d.state.writeDepth) || d.state.noDepthWrite ? 0 : 1);
                logicalDepthMask = depthMask;
                if (depthTest != cache.depthTest)
                {
                    if (depthTest)
                    {
                        glEnable(GL_DEPTH_TEST);
                        glDepthFunc(GL_LEQUAL);
                    }
                    else
                        glDisable(GL_DEPTH_TEST);
                    cache.depthTest = depthTest;
                }
                auto tex = d.state.texture ? textures.find(d.state.texture) : textures.end();
                if (d.state.texture && tex == textures.end())
                    ++texStats.missing;
                const int textured = d.state.previousFrame ? 5 : d.state.reflectionSample ? 2 : (d.state.refractionSample ? 3 : (d.state.screenCopy ? 4 : (tex != textures.end() ? 1 : 0)));
#if !defined(PS2X_NATIVE_VITA) && !defined(SOTC_ALPHA_LEGACY_TEST)
                const bool framebufferOnlyAlpha = d.state.framebufferOnlyAlphaFail &&
                    !d.state.fresnel && textured <= 1 && !d.state.debugColour;
#else
                constexpr bool framebufferOnlyAlpha = false;
#endif
                const bool conditionalAlpha = framebufferOnlyAlpha && !depthFree;
                const auto setDepthMask = [&](int mask) {
                    if (mask != cache.depthMask)
                    {
                        glDepthMask(mask ? GL_TRUE : GL_FALSE);
                        cache.depthMask = mask;
                    }
                };
                if (!conditionalAlpha || !depthMask)
                    setDepthMask(depthMask);
                if (textured == 5)
                {
                    bindTexture(0, previous.texture);
                    cache.texture = ~0u;
                }
                if (textured == 3 || textured == 4)
                {
                    const int source = textured == 4 ? hazeFrom : waterFrom;
                    const auto hazeSource = hazeSourceTextures.find(d.state.order);
                    const GLuint redrawn = textured == 4 ? (hazeSource == hazeSourceTextures.end() ? 0u : hazeSource->second) : waterSource;
                    const GLuint sampled = redrawn && source != 2 ? redrawn :
                        (source == 2 ? previous.texture : (source == 1 ? snapshot.texture : refraction.texture));
#if defined(__ANDROID__)
                    if (!sampled)
                        continue;
#endif
                    bindTexture(3, sampled);
                }
                float maxLod = std::max(d.state.maxLod, 0.0f);
                if (textured == 1)
                {
                    tex->second.used = arenaFrame;
                    uint32_t filter = d.state.screen ? 2u : frameFilter;
#if !defined(PS2X_NATIVE_VITA)
                    if (filter >= 3u)
                    {
                        // Use the pixel footprint for anisotropic world surfaces. The
                        // GS's explicit LOD handles draws that limit the mip range,
                        // UI and FB_ONLY depth coverage.
                        const uint32_t levels = tex->second.levels;
                        if (maxAnisotropy >= 2.0f && levels > 1u && maxLod >= static_cast<float>(levels - 1u) &&
                            !d.state.background && !d.state.framebufferOnlyAlphaFail)
                            maxLod = -1.0f;
                        else
                            filter = 2u;
                    }
#endif
                    const uint32_t clamp = d.state.clamp & 3u;
                    const bool setWrap = tex->second.clamp != clamp;
                    const bool setFilter = tex->second.filter != filter;
                    if (cache.texture != tex->second.name || setWrap || setFilter)
                    {
                        // A refraction draw may leave unit 3 active. One bind
                        // also selects unit 0 for both parameter updates.
                        bindTexture(0, tex->second.name);
                        cache.texture = tex->second.name;
#if defined(__ANDROID__)
                        ++calls.textures;
#endif
                    }
                    if (setWrap)
                    {
                        tex->second.clamp = clamp;
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (clamp & 1u) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (clamp & 2u) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
                    }
                    if (setFilter)
                    {
                        tex->second.filter = filter;
                        const bool mipped = tex->second.levels > 1u;
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                        filter == 0 ? (mipped ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST)
                                                    : (filter == 1 ? (mipped ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR) : (mipped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR)));
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == 0 ? GL_NEAREST : GL_LINEAR);
#if !defined(PS2X_NATIVE_VITA)
                        // Anisotropic levels 3..6 = 2x..16x, capped by the GPU.
                        if (maxAnisotropy >= 2.0f)
                            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT,
                                            filter >= 3u ? std::min(maxAnisotropy, static_cast<float>(1u << (filter - 2u))) : 1.0f);
#endif
                    }
                }
                const float misc[4] = {d.state.fresnel ? -1.0f : (d.state.lit ? 1.0f : 0.0f), d.state.opacity, d.state.uvOffset[0], d.state.uvOffset[1]};
                const bool suppressMaterialFog = !d.state.background && d.state.order == 18u && d.state.backgroundVertexFog;
                const bool vertexFog = fog.vertexFog && !d.state.screen && !suppressMaterialFog &&
                    (!d.state.background || d.state.backgroundVertexFog || bgFog);
#if defined(PS2X_NATIVE_VITA)
                // No depth texture for the zFog pass: the world before its layer
                // blends to the background by its own depth here, slice for slice.
                const bool zFogged = fogOn && fog.steps > 0 && !d.state.screen && !d.state.background && d.state.order < fog.order;
#else
                const bool zFogged = false;
#endif
                const float fogA[4] = {fog.start, fog.width, static_cast<float>(fog.steps), (!backgroundOnly && fogOn && (d.state.fogged || zFogged)) ? 1.0f : 0.0f};
                const float fogB[4] = {d.nearClip, native_renderer::tuning().smoothFog ? 1.0f : 0.0f, vertexFog ? 1.0f : 0.0f, fog.base};
                // The mirror's ripple (t, H) where a reflection reads no mip level.
                const float fogC[4] = {fog.scale, d.state.reflectionSample ? d.state.mirrorRipple[0] : d.state.lodK,
                                       d.state.reflectionSample ? d.state.mirrorRipple[1] : d.state.lodScale, d.state.reflectionSample ? 0.0f : maxLod};
                const float fogColour[4] = {fog.colour[0], fog.colour[1], fog.colour[2], static_cast<float>(textured)};
                float debug[4] = {static_cast<float>(d.state.debugColour & 0xFFu) / 255.0f, static_cast<float>((d.state.debugColour >> 8) & 0xFFu) / 255.0f,
                                  static_cast<float>((d.state.debugColour >> 16) & 0xFFu) / 255.0f, d.state.debugColour ? 1.0f : 0.0f};
                if (d.state.reflectionSample || d.state.refractionSample)
                {
                    for (int k = 0; k < 3; ++k)
                        debug[k] = d.state.reflectionTint[k];
                    debug[3] = -d.state.reflectionTint[3];
                }
                uniform4(uMisc, misc, 1);
                uniform4(uFogA, fogA, 1);
                uniform4(uFogB, fogB, 1);
                uniform4(uFogC, fogC, 1);
                uniform4(uFogColour, fogColour, 1);
                uniform4(uDebug, debug, 1);
#if defined(__linux__) && !defined(__ANDROID__)
                const bool traceHaze = waterCopyTraceActive && textured == 4 && d.state.order == 19u && waterCopyTraceDraws++ < 4u;
                GLuint traceQuery = 0;
                bool traceQueryStarted = false;
                if (traceHaze) {
                    GLint active = 0, source = 0;
                    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
                    glActiveTexture(GL_TEXTURE3); glGetIntegerv(GL_TEXTURE_BINDING_2D, &source);
                    glActiveTexture(active);
                    std::fprintf(stderr, "[water-copy-draw] frame=%llu trace=%u mesh=%016llx order=%u blend=%u "
                                 "opacity=%.6f hazeSource=%.3f redraw=%.3f texture=%d count=%u first=%d\n",
                                 (unsigned long long)arenaFrame, waterCopyTraceFrames, (unsigned long long)d.mesh,
                                 d.state.order, static_cast<unsigned>(d.state.blend), d.state.opacity,
                                 static_cast<double>(hazeFrom), native_renderer::tuning().midFrameRedraw,
                                 source, mesh->second.count, firstVertex);
                    if (const Target *sample = waterCopyTraceTarget(source))
                        traceWaterCopy("haze-sample", *sample, nullptr, d.state.order, source);
                    traceWaterCopy("haze-before", target, nullptr, d.state.order, source);
                    traceWaterGeometry(d, mesh->second);
                    GLint samples = 0, anySamples = 0, conservativeSamples = 0;
                    glGetQueryiv(GL_SAMPLES_PASSED, GL_CURRENT_QUERY, &samples);
                    glGetQueryiv(GL_ANY_SAMPLES_PASSED, GL_CURRENT_QUERY, &anySamples);
                    static const bool conservativeQuery = [] {
                        GLint major = 0, minor = 0;
                        glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
                        if (major > 4 || (major == 4 && minor >= 3)) return true;
                        GLint count = 0; glGetIntegerv(GL_NUM_EXTENSIONS, &count);
                        for (GLint i = 0; i < count; ++i)
                            if (std::strcmp(reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i)), "GL_ARB_ES3_compatibility") == 0)
                                return true;
                        return false;
                    }();
                    if (conservativeQuery)
                        glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, GL_CURRENT_QUERY, &conservativeSamples);
                    if (!samples && !anySamples && !conservativeSamples) {
                        glGenQueries(1, &traceQuery);
                        glBeginQuery(GL_SAMPLES_PASSED, traceQuery);
                        GLint current = 0;
                        glGetQueryiv(GL_SAMPLES_PASSED, GL_CURRENT_QUERY, &current);
                        traceQueryStarted = traceQuery && current == static_cast<GLint>(traceQuery);
                    }
                    if (!traceQueryStarted)
                        std::fprintf(stderr, "[water-copy-coverage] frame=%llu trace=%u skipped=1 active=%d,%d,%d error=%x\n",
                                     (unsigned long long)arenaFrame, waterCopyTraceFrames, samples, anySamples,
                                     conservativeSamples, glGetError());
                }
#endif
#if !defined(PS2X_NATIVE_VITA)
                if (conditionalAlpha)
                {
                    float alphaTest[4] = {1.0f, static_cast<float>(d.state.alphaReference), 0.0f, 0.0f};
                    const Mesh &m = mesh->second;
                    if (!depthMask)
                    {
                        uniform4(uAlphaTest, alphaTest, 1);
                        drawMesh(m, firstVertex); // ZMSK/overlay: every alpha writes only colour
                    }
                    else
                    {
                        const float texMin = tex != textures.end() ? tex->second.alphaMin : 128.0f;
                        const float texMax = tex != textures.end() ? tex->second.alphaMax : 128.0f;
                        const auto classify = [&](const std::array<uint8_t, 2> &range) {
                            if (!d.state.alphaReference) return 1;
                            if (!std::isfinite(d.state.opacity) || d.state.opacity < 0.0f || d.state.opacity > 2.0f) return 0;
                            // Texture filtering and vertex interpolation stay inside these
                            // bounds. Keep a margin for floating-point interpolation at AREF.
                            const float lo = texMin * (static_cast<float>(range[0]) / 128.0f) * d.state.opacity;
                            const float hi = texMax * (static_cast<float>(range[1]) / 128.0f) * d.state.opacity;
                            if (lo >= d.state.alphaReference + 0.01f) return 1;
                            if (hi < d.state.alphaReference - 0.01f) return -1;
                            return 0;
                        };
                        const uint32_t triangles = m.count / 3u;
                        const int meshKind = classify({m.alphaMin, m.alphaMax});
                        // Android too: these single and paired draws replace
                        // per-triangle ranges, and the driver's per-draw cost
                        // dominated its render thread.
                        if (meshKind < 0 && alphaBatching())
                        {
                            // Every fragment takes FB_ONLY. Keep the depth test and colour
                            // shader active; only the depth replay consumes the reference.
                            setDepthMask(0);
                            alphaTest[1] = 0.0f;
                            uniform4(uAlphaTest, alphaTest, 1);
                            if (triangles)
                            {
                                bindMeshIndices(m);
                                drawMeshRange(m, firstVertex, 0u, triangles * 3u);
                                ++alphaRangeDraws;
                            }
                            continue;
                        }
                        setDepthMask(1);
                        uniform4(uAlphaTest, alphaTest, 1);
                        const bool depthWritersOverwrite = d.state.blend == native_renderer::Blend::Opaque ||
                            (d.state.blend == native_renderer::Blend::Normal && (d.state.alphaReference >= 128u || alphaFastOrder()));
                        if (!meshKind && triangles > 1u && depthWritersOverwrite && alphaBatching())
                        {
                            // A closer depth write can only remove earlier colour
                            // that it completely overwrites. At AREF >= 128 the
                            // normal blend's alpha is saturated for depth writers.
                            // Final depth can therefore reject those earlier
                            // fragments while colour still uses submission order.
                            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                            alphaTest[2] = 1.0f;
                            uniform4(uAlphaTest, alphaTest, 1);
                            drawMesh(m, firstVertex);
                            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                            glDepthMask(GL_FALSE);
                            alphaTest[2] = 0.0f;
                            uniform4(uAlphaTest, alphaTest, 1);
                            drawMesh(m, firstVertex);
                            glDepthMask(GL_TRUE);
                            ++alphaRangeDraws;
                            ++alphaDepthDraws;
                            // Refractive/screen-copy draws never take this path.
                            continue;
                        }
                        if (triangles)
                            bindMeshIndices(m);
                        const bool batch = !meshKind && alphaBatching() && target.width && target.height &&
                                           std::all_of(std::begin(d.clip), std::end(d.clip), [](float v) { return validAlphaInput(v); }) &&
                                           (m.dynamic ? m.frame == arenaFrame : m.skinned ? m.alphaIndices.size() == m.count : m.alphaPositions.size() == m.count);
                        const uint32_t paletteCount = std::min(d.state.skinPaletteCount, native_renderer::kSkinPaletteQwords);
                        const float *palette = batch && m.skinned ? alphaSkinPalette(d, paletteCount) : nullptr;
                        const double padX = 2.0 / target.width, padY = 2.0 / target.height; // one pixel for clipping and raster subpixel rounding
                        bool useBounds = batch && (!m.skinned || palette);
                        if (useBounds && m.skinned)
                        {
                            try
                            {
                                alphaVertexBounds.assign(m.alphaSkinPositions.size(), {});
                            }
                            catch (const std::bad_alloc &)
                            {
                                useBounds = false;
                            }
                        }
                        AlphaBounds nextBounds;
                        uint32_t nextTriangle = triangles;
                        const auto bounds = [&](uint32_t triangle) {
                            if (nextTriangle != triangle)
                            {
                                nextBounds = alphaTriangleBounds(m, d, triangle, palette, paletteCount, padX, padY);
                                nextTriangle = triangle;
                            }
                            return nextBounds;
                        };
                        const auto triangleKind = [&](uint32_t triangle) {
                            return meshKind || m.triangleAlpha.empty() ? meshKind : classify(m.triangleAlpha[triangle]);
                        };
                        bool depthWrites = true;
                        const auto writeDepth = [&](bool enabled) {
                            if (enabled != depthWrites)
                            {
                                glDepthMask(enabled ? GL_TRUE : GL_FALSE);
                                depthWrites = enabled;
                            }
                        };
#if defined(PS2X_NATIVE_GL_SHARED)
                        static const bool enablePhasePairing = [] {
                            const char *value = std::getenv("SOTC_GL_ALPHA_PHASE_PAIR");
                            return !value || std::strcmp(value, "0") != 0;
                        }();
                        const bool pairPhases = enablePhasePairing && alphaBatching() && !meshKind && triangles > 1u;
#else
                        constexpr bool pairPhases = false;
#endif
                        bool depthOnly = false;
                        const auto setDepthOnly = [&](bool enabled) {
                            if (enabled == depthOnly)
                                return;
                            depthOnly = enabled;
                            const GLboolean colour = enabled ? GL_FALSE : GL_TRUE;
                            glColorMask(colour, colour, colour, !enabled && writeAlpha ? GL_TRUE : GL_FALSE);
                            alphaTest[2] = enabled ? 1.0f : 0.0f;
                            uniform4(uAlphaTest, alphaTest, 1);
                        };
                        const auto drawRange = [&](uint32_t from, uint32_t end, bool onlyDepth, bool updateDepth) {
                            setDepthOnly(onlyDepth);
                            writeDepth(updateDepth);
                            drawMeshRange(m, firstVertex, from * 3u, (end - from) * 3u);
                            if (onlyDepth)
                                ++alphaDepthDraws;
                            else
                                ++alphaRangeDraws;
                        };
                        uint32_t pendingFirst = 0, pendingEnd = 0;
                        bool pendingDepth = false;
                        const auto finishPending = [&] {
                            if (pendingFirst != pendingEnd)
                            {
                                drawRange(pendingFirst, pendingEnd, pendingDepth, pendingDepth);
                                pendingFirst = pendingEnd;
                            }
                        };
                        for (uint32_t i = 0; i < triangles;)
                        {
                            const int kind = triangleKind(i);
                            uint32_t end = i + 1u;
                            if (meshKind)
                                end = triangles;
                            else if (kind)
                                while (end < triangles && triangleKind(end) == kind) ++end;
                            else if (useBounds)
                            {
                                const AlphaBounds first = bounds(i);
                                if (first.offscreen())
                                {
                                    finishPending();
                                    ++alphaCulledTriangles;
                                    ++i;
                                    continue;
                                }
                                if (first.valid)
                                {
                                    // The colour-only range and its conditional Z replay
                                    // can commute solely where their sample coverage is
                                    // disjoint. Keep submission order within both ranges.
                                    std::array<AlphaBounds, 16> group;
                                    group[0] = first;
                                    while (end < triangles && end - i < group.size() && !triangleKind(end))
                                    {
                                        const AlphaBounds next = bounds(end);
                                        if (!next.valid || next.behindNear || std::any_of(group.begin(), group.begin() + (end - i),
                                                                       [&](const AlphaBounds &previous) { return previous.overlaps(next); }))
                                            break;
                                        group[end - i] = next;
                                        ++end;
                                    }
                                }
                            }
                            if (kind)
                            {
                                finishPending();
                                drawRange(i, end, false, kind > 0);
                            }
                            else
                            {
                                // In a single primitive or a disjoint group each passing
                                // fragment passes GL_LEQUAL against its own Z, and failed
                                // alpha leaves Z untouched. Its Z can precede its colour.
                                // Keep primitive order in each phase: colour A, Z A+B,
                                // colour B+C, Z C+D. Never bridge a culled or known range.
                                alphaSplitTriangles += end - i;
                                const bool hasPending = pendingFirst != pendingEnd;
                                const bool startWithDepth = hasPending && pendingDepth;
                                drawRange(hasPending ? pendingFirst : i, end, startWithDepth, startWithDepth);
                                pendingFirst = i;
                                pendingEnd = end;
                                pendingDepth = !startWithDepth;
                                if (!pairPhases)
                                    finishPending();
                            }
                            i = end;
                        }
                        finishPending();
                        setDepthOnly(false);
                        writeDepth(true);
                        cache.depthMask = 1;
                    }
                }
                else
                {
                    // Untextured screen fades have no depth phase and blend all the way
                    // to zero on the GS. Cutting off their low alpha makes a visible edge.
                    const bool screenFade = d.state.screen && !d.state.screenDepthTest &&
                        !d.state.texture && textured == 0 && d.state.blend == native_renderer::Blend::Normal;
                    const float keepColour[4] = {1.0f, 0.0f, 0.0f, 0.0f};
                    uniform4(uAlphaTest, framebufferOnlyAlpha || screenFade ? keepColour : noAlphaTest, 1);
                    drawMesh(mesh->second, firstVertex);
                }
#else
                drawMesh(mesh->second, firstVertex);
#endif
#if defined(__linux__) && !defined(__ANDROID__)
                if (traceHaze) {
                    if (traceQueryStarted) {
                        glEndQuery(GL_SAMPLES_PASSED);
                        GLuint samples = 0;
                        glGetQueryObjectuiv(traceQuery, GL_QUERY_RESULT, &samples);
                        std::fprintf(stderr, "[water-copy-coverage] frame=%llu trace=%u skipped=0 samples=%u error=%x\n",
                                     (unsigned long long)arenaFrame, waterCopyTraceFrames, samples, glGetError());
                    }
                    if (traceQuery) glDeleteQueries(1, &traceQuery);
                    traceWaterCopy("haze-after", target, nullptr, d.state.order);
                }
#endif
            }
            resolveShadows();
            if (logicalDepthMask == 1 && cache.depthMask == 0)
            {
                glDepthMask(GL_TRUE);
                cache.depthMask = 1;
            }
            if (!writeAlpha)
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
#if PS2X_GL_MESH_VAO
            bindGlobalVao(); // the attributes below belong to the shared array, not a mesh's
#endif
            for (GLuint i = 1; i < 6; ++i)
                glDisableVertexAttribArray(i);
        };

        if (haveMirror)
        {
            pass(reflection, false, 0, ~0u, false, true);
#if defined(__ANDROID__)
            discardDepthStencil(reflection);
#endif
        }
        if (backdropPass)
        {
            pass(backdropTarget, true);
#if defined(__ANDROID__)
            discardDepthStencil(backdropTarget);
#endif
            if (fogOn)
            {
                // bgEnd keeps a 256 x 256 copy. A single bilinear sample can
                // miss thin scenery when the rendered footprint exceeds two pixels.
#if !defined(PS2X_NATIVE_VITA) && !defined(__ANDROID__)
                const uint32_t w = backgroundSmall.width, h = backgroundSmall.height;
                if (backdropTarget.width > 2u * w || backdropTarget.height > 2u * h)
                {
                    const bool wideFootprint = backdropTarget.width > 4u * w || backdropTarget.height > 4u * h;
                    const float offsets[4] = {1.0f / w, 1.0f / h, wideFootprint ? 4.0f : 2.0f, 0.0f};
                    bindTexture(0, backdropTarget.texture);
                    quad(backgroundSmall, 19, QuadBlend::None, offsets);
                }
                else
#endif
                    copy(backdropTarget, backgroundSmall);
            }
        }
#if defined(PS2X_NATIVE_VITA)
        const bool bloomOn = false; // the Mac's reads depth; the Vita's is vitaBloom
        const bool vitaBloom = bloom.enabled && bloom.color[3] > 0.0f;
        const bool dofOn = false;
#else
        static const bool oldBloom = std::getenv("SOTC_BLOOM_OLD") != nullptr;
#if defined(__ANDROID__)
        const auto ensureGsBloom = [&] {
            constexpr uint32_t sizes[] = {256u, 128u, 64u, 64u, 64u, 128u, 256u};
            for (size_t i = 0; i < std::size(sizes); ++i)
                if (!ensureAndroidTarget(gsBloom[i], sizes[i], sizes[i]))
                    return false;
            return true;
        };
        const bool bloomOn = bloom.enabled && (oldBloom ? ensureLegacyBloom(3) : ensureGsBloom());
#else
        const bool bloomOn = bloom.enabled;
#endif
        const bool dofOn = dof.enabled && dof.slices > 0;
#endif
        auto doBloom = [&]
        {
            const float a[4] = {bloom.threshold, bloom.zA, bloom.zB, 0};
            const float maskColour[4] = {bloom.maskColor[0], bloom.maskColor[1], bloom.maskColor[2], 1};
            bindTexture(2, color.depth);
#if !defined(PS2X_NATIVE_VITA)
            if (!oldBloom)
            {
                // The GS chain, as the Metal renderer does it (see there).
                quad(gsBloom[0], 15, QuadBlend::None, a, maskColour);
                bindTexture(0, gsBloom[0].texture);
                quad(gsBloom[1], 0, QuadBlend::None);
                bindTexture(0, gsBloom[1].texture);
                quad(gsBloom[2], 0, QuadBlend::None);
                bindTexture(0, gsBloom[2].texture);
                const bool temporal = bloom.temporal > 0.0f;
                if (temporal)
                {
                    const float alpha[4] = {gsBloomHistory ? bloom.temporal : 0.0f, 0, 0, 0};
                    bindTexture(1, gsBloomHistory ? gsBloom[4].texture : gsBloom[2].texture);
                    quad(gsBloom[3], 17, QuadBlend::None, alpha);
                    const auto r64 = native_renderer::detail::gsBloomBlurParameters(64.0f, bloom.temporal);
                    bindTexture(0, gsBloom[3].texture);
                    quad(gsBloom[4], 16, QuadBlend::None, r64.data());
                    gsBloomHistory = true;
                }
                // The newly reduced GS mask has alpha 0x80 before its temporal blend.
                const auto r128 = native_renderer::detail::gsBloomBlurParameters(128.0f, temporal ? bloom.temporal : 1.0f);
                quad(gsBloom[5], 16, QuadBlend::None, r128.data());
                bindTexture(0, gsBloom[5].texture);
                quad(gsBloom[6], 0, QuadBlend::None);
                const float scale[4] = {static_cast<float>(width) / 512.0f, static_cast<float>(height) / 448.0f, 0, 0};
                const float colour[4] = {bloom.color[0], bloom.color[1], bloom.color[2], bloom.color[3]};
                bindTexture(0, gsBloom[6].texture);
                quad(colorPlain, 18, QuadBlend::Add, scale, colour);
                return;
            }
#endif
            quad(bloomTex[0], 8, QuadBlend::None, a, maskColour);
            const int rounds = std::clamp(static_cast<int>(native_renderer::tuning().bloomRounds + 0.5f), 1, 8); // F10 panel (SOTC_BLOOM_ROUNDS)
            const float spreadGrow = native_renderer::tuning().bloomSpread;
            blur(rounds, spreadGrow);
            // Last frame's bloom over this one's with alpha `temporal` (98% history).
            const float amount[4] = {bloomHistory ? 1.0f - bloom.temporal : 1.0f, 0, 0, 0};
            bindTexture(0, bloomTex[0].texture);
            bindTexture(1, bloomHistory ? bloomTex[2].texture : bloomTex[0].texture);
            quad(bloomTex[1], 2, QuadBlend::None, amount);
            std::swap(bloomTex[1], bloomTex[2]);
            bloomHistory = true;
            const float colour[4] = {bloom.color[0], bloom.color[1], bloom.color[2], bloom.color[3]};
            bindTexture(0, bloomTex[2].texture);
            quad(colorPlain, 10, QuadBlend::Add, nullptr, colour);
        };
        auto doBlur = [&](const native_renderer::ScreenBlur &b, const Target *redrawn)
        {
            if (b.steps <= 0)
                return;
            if (!redrawn && !snapshotColor())
                return;
            bindTexture(0, redrawn ? redrawn->texture : snapshot.texture);
            for (int i = 0; i < b.steps; ++i)
            {
                const float f = static_cast<float>(b.steps - i) / static_cast<float>(b.steps);
                const float params[4] = {(b.scale - 1.0f) * f + 1.0f, std::fabs(b.angle) >= 0.01570796f ? -b.angle * f : 0.0f,
                                         b.dx * f / 256.0f, -b.dy * f / 224.0f}; // PS2 pixels
                const float alpha[4] = {1.0f / static_cast<float>(i + 1), 0, 0, 0};
                quad(color, 3, QuadBlend::Over, alpha, nullptr, params, true);
            }
        };
        // bossDeathEffect (layer 8): the layer drawn apart into a buffer cleared
        // to nothing, reduced to 256, 128, 64 and blurred, back to 256; laid
        // over the picture sharp (amountA) and blurred (amountB), in the tint.
        auto doGlow = [&]
        {
            pass(glowTarget, false, glow.order, glow.order + 1u, true, false, true);
            auto reduce = [&](const Target &from, const Target &to, float shift)
            {
                const float offset[4] = {shift / static_cast<float>(from.width), shift / static_cast<float>(from.height), 0, 0};
                bindTexture(0, from.texture);
                quad(to, 13, QuadBlend::None, offset);
            };
            reduce(glowTarget, glowSmall[0], 0.0f);
            if (glow.rounds > 0)
            {
                reduce(glowSmall[0], glowSmall[1], 0.0f);
                if (glow.rounds > 1)
                {
                    reduce(glowSmall[1], glowSmall[2], 0.0f);
                    if (glow.rounds > 2)
                        for (int i = 0; i <= glow.rounds; ++i)
                        {
                            reduce(glowSmall[2], glowSmall[3], 0.5f);
                            reduce(glowSmall[3], glowSmall[2], -0.5f);
                        }
                    reduce(glowSmall[2], glowSmall[1], 0.0f);
                }
                reduce(glowSmall[1], glowSmall[0], 0.0f);
            }
            const std::pair<const Target *, float> layers[2] = {{&glowTarget, glow.amountA}, {&glowSmall[0], glow.amountB}};
            for (const auto &[source, amount] : layers)
            {
                if (!(amount > 0.0f))
                    continue;
                const float tint[4] = {glow.tint[0], glow.tint[1], glow.tint[2], amount};
                bindTexture(0, source->texture);
                quad(color, 14, QuadBlend::Over, tint);
            }
        };
        auto doShadow = [&]
        {
            // Extract the nonzero count against the main picture's stencil.
            bindTarget(shadowTarget);
#if defined(__ANDROID__)
            bindTexture(0, 0);
#endif
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_STENCIL_TEST);
            glStencilMask(0xFF);
            glStencilFunc(GL_NOTEQUAL, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
#if defined(PS2X_NATIVE_VITA)
            // The stencil count is in the main picture's own framebuffer:
            // write the mask over it, in its alpha... not on the Vita yet.
            glDisable(GL_STENCIL_TEST);
            return;
#endif
            {
                bindTarget(shadowTarget);
                useQuad(6);
                glDisable(GL_DEPTH_TEST);
                glDisable(GL_BLEND);
#if defined(PS2X_NATIVE_VITA)
                glUniform1f(uniform(false, "uMode"), 6.0f);
#else
                glUniform1i(uniform(false, "uMode"), 6);
#endif
                const float zero[4] = {0, 0, 0, 0};
                glUniform4fv(uniform(false, "uQuad"), 1, zero);
#if PS2X_GL_MESH_VAO
                bindGlobalVao();
#endif
                glBindBuffer(GL_ARRAY_BUFFER, quadBuffer);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glDisable(GL_STENCIL_TEST);
            const Target *filtered = &glowSmall[0];
            if (legacyBlur)
            {
                bindTexture(0, shadowTarget.texture);
                quad(bloomTex[0], 7, QuadBlend::None);
                blur(std::atoi(legacyBlur));
                filtered = &bloomTex[0];
            }
            else
            {
                // Keep the GS's 256 -> 128 -> 256 footprint at every render scale.
                if (shadowTarget.width >= 2u * filtered->width && shadowTarget.height >= 2u * filtered->height)
                {
                    // Two bilinear samples can skip coverage once either axis spans more than four source pixels.
                    const bool wideFootprint = shadowTarget.width > 4u * filtered->width ||
                                               shadowTarget.height > 4u * filtered->height;
                    const float offsets[4] = {1.0f / filtered->width, 1.0f / filtered->height, wideFootprint ? 4.0f : 2.0f, 0.0f};
                    bindTexture(0, shadowTarget.texture);
                    quad(glowSmall[0], 19, QuadBlend::None, offsets);
                }
                else
                    copy(shadowTarget, glowSmall[0]);
                copy(glowSmall[0], glowSmall[1]);
                copy(glowSmall[1], glowSmall[0]);
            }
            const float amount[4] = {softAmount, 0, 0, 0};
            bindTexture(0, filtered->texture);
            quad(color, 9, QuadBlend::Darken, amount);
        };
        auto copyWaterRefraction = [&]([[maybe_unused]] const Target &source)
        {
#if !defined(PS2X_NATIVE_VITA)
            copy(source, waterRefraction);
            copy(waterRefraction, waterRefractionHalf);
            copy(waterRefractionHalf, waterRefraction);
            waterSource = waterRefraction.texture;
#endif
        };
        std::sort(screenCopyOrders.begin(), screenCopyOrders.end());
        screenCopyOrders.erase(std::unique(screenCopyOrders.begin(), screenCopyOrders.end()), screenCopyOrders.end());
        // Submission order is not layer order. Every consumer layer needs the
        // picture immediately before itself, even when another layer submitted
        // its copy draw first. In particular underwater19 cannot read a copy
        // scheduled at23 (or the previous frame's DoF/refraction scratch).
        std::vector<uint32_t> copyOrders = screenCopyOrders;
        if (haveRefraction) copyOrders.push_back(9u);
        std::sort(copyOrders.begin(), copyOrders.end());
        copyOrders.erase(std::unique(copyOrders.begin(), copyOrders.end()), copyOrders.end());
#if !defined(PS2X_NATIVE_VITA)
        const bool usesFullSizeEffectSource = (haveRefraction && waterFrom == 1) ||
            (!screenCopyOrders.empty() && hazeFrom == 1);
#else
        const bool usesFullSizeEffectSource = true;
#endif
        auto doRefraction = [&]([[maybe_unused]] uint32_t order)
        {
            // The copies the chosen sources need (Tuning hazeSource / waterSource).
            if (hazeFrom == 2 && waterFrom == 2)
                return;
#if defined(__linux__) && !defined(__ANDROID__)
            traceWaterCopy("screen-source", color, nullptr, order);
#endif
            const bool haveSnapshot = usesFullSizeEffectSource && snapshotColor();
#if defined(__linux__) && !defined(__ANDROID__)
            if (haveSnapshot)
                traceWaterCopy("screen-snapshot", snapshot, &color, order);
#endif
            const Target &source = haveSnapshot ? snapshot : colorPlain;
            if (enhancedWater && order == 9u)
                copyWaterRefraction(source);
#if defined(__ANDROID__)
            const bool legacyCopy = (haveRefraction && order == 9u && waterFrom == 0 && !enhancedWater) ||
                (hazeFrom == 0 && std::binary_search(screenCopyOrders.begin(), screenCopyOrders.end(), order));
#else
            const bool legacyCopy = enhancedWater
                ? hazeFrom == 0 && std::binary_search(screenCopyOrders.begin(), screenCopyOrders.end(), order)
                : hazeFrom == 0 || waterFrom == 0;
#endif
            if (legacyCopy)
            {
#if defined(__ANDROID__)
                if (!ensureAndroidTarget(refraction, 256u, 256u))
                    return;
#endif
                copy(source, refraction);
#if defined(__linux__) && !defined(__ANDROID__)
                traceWaterCopy("screen-256", refraction, &source, order);
#endif
#if defined(__ANDROID__)
                if (!ensureAndroidTarget(refractionHalf, 128u, 128u))
                    return;
#endif
                copy(refraction, refractionHalf);
#if defined(__linux__) && !defined(__ANDROID__)
                traceWaterCopy("screen-128", refractionHalf, &refraction, order);
#endif
                copy(refractionHalf, refraction);
#if defined(__linux__) && !defined(__ANDROID__)
                traceWaterCopy("screen-restored-256", refraction, &refractionHalf, order);
#endif
            }
            // Each draw binds its source (textured 3 / 4 in pass).
        };
        auto doFog = [&]
        {
            const float a[4] = {fog.start, fog.width, static_cast<float>(fog.steps), 0};
            bindTexture(0, backgroundSmall.texture);
            bindTexture(2, color.depth);
            quad(colorPlain, 12, QuadBlend::Over, a);
        };
        auto doDof = [&]
        {
#if defined(__ANDROID__)
            if (!ensureAndroidTarget(refraction, 256u, 256u) ||
                (dof.rounds > 0 && !ensureAndroidTarget(refractionHalf, 128u, 128u)) ||
                (dof.rounds > 1 && !ensureAndroidTarget(glowSmall[2], 64u, 64u)))
                return;
#endif
            // These targets are separate from the main picture. Downsample the
            // live color directly unless a later draw reads the full-size snapshot.
            const bool haveSnapshot = usesFullSizeEffectSource && snapshotColor();
            const Target &source = haveSnapshot ? snapshot : colorPlain;
#if !defined(PS2X_NATIVE_VITA) && !defined(__ANDROID__)
            // Keep the PS2-sized copy and cover its wider texel footprint
            // when the game is rendered at higher resolutions.
            if (source.width >= 2u * refraction.width && source.height >= 2u * refraction.height)
            {
                const bool wideFootprint = source.width >= 4u * refraction.width ||
                                           source.height >= 4u * refraction.height;
                const float offsets[4] = {1.0f / refraction.width, 1.0f / refraction.height,
                                          wideFootprint ? 4.0f : 2.0f, 0.0f};
                bindTexture(0, source.texture);
                quad(refraction, 19, QuadBlend::None, offsets);
            }
            else
#endif
                copy(source, refraction);
            if (dof.rounds > 0)
            {
                copy(refraction, refractionHalf);
                if (dof.rounds > 1)
                {
                    // The completed glow pass has released its 64 x 64 scratch.
                    copy(refractionHalf, glowSmall[2]);
                    copy(glowSmall[2], refractionHalf);
                }
                copy(refractionHalf, refraction);
            }
            const float a[4] = {dof.zA, dof.zB, static_cast<float>(dof.focusZ), static_cast<float>(dof.slices)};
            bindTexture(0, refraction.texture);
            bindTexture(2, color.depth);
            quad(colorPlain, 11, QuadBlend::Over, a);
        };
        // The Vita's bloom (no depth textures): at the bloom's layer, the
        // picture's alpha becomes its mask: 0 everywhere, then 1 where a
        // full-screen quad at the threshold's depth passes the depth test
        // (what lies beyond GS Z threshold + 1: the sky and the far
        // landscape). The rest of the frame keeps that alpha; the mask is
        // reduced and blurred after the frame, and that glow is added here,
        // at the bloom's layer, the next frame (under the 2D drawn later, as
        // the PS2 adds it: one frame late, under the game's own 98% history).
        auto bloomMask = [&]
        {
            if (bloomHistory)
            {
                // Strength x 0.46: this glow is the narrow one the Mac had
                // before the GS chain (its strength was set by eye then).
                const float colour[4] = {bloom.color[0], bloom.color[1], bloom.color[2], bloom.color[3] * 0.46f};
                bindTexture(0, bloomTex[2].texture);
                quad(color, 10, QuadBlend::Add, nullptr, colour);
            }
            float dt = 1.0f;
            if (bloom.zB > 0.0f)
                dt = std::clamp(1.0f - 0.1f * (bloom.threshold + 1.0f - bloom.zA) / bloom.zB, 0.0f, 1.0f);
            bindTarget(color);
            useQuad(8);
            glEnable(GL_BLEND); // colour kept, alpha written
            glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);
            glDisable(GL_CULL_FACE);
            glDisable(GL_STENCIL_TEST);
            glDepthMask(GL_FALSE);
#if PS2X_GL_MESH_VAO
            bindGlobalVao();
#endif
            glBindBuffer(GL_ARRAY_BUFFER, quadBuffer);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            for (GLuint i = 1; i < 4; ++i)
                glDisableVertexAttribArray(i);
            for (int k = 0; k < 2; ++k)
            {
                const float a[4] = {k ? 1.0f : 0.0f, 0, 0, 0}, q[4] = {k ? 2.0f * dt - 1.0f : -1.0f, 0, 0, 0};
                if (k)
                {
                    glEnable(GL_DEPTH_TEST);
                    glDepthFunc(GL_LEQUAL);
                }
                else
                    glDisable(GL_DEPTH_TEST);
                glUniform4fv(uniform(false, "uA"), 1, a);
                glUniform4fv(uniform(false, "uQuad"), 1, q);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            keepAlpha = true;
            glDepthFunc(GL_LEQUAL);
        };
        struct Event
        {
            uint32_t order;
            int blur; // -1 bloom, -2 glow, -3 shadows, -4 refraction copy, -5 depth of field, -9 solar flare
            int prefix = -1; // midFrameRedraw: the target its picture so far was drawn into
        };
        std::vector<Event> events;
        if (dofOn)
            events.push_back({dof.order, -5});
#if !defined(PS2X_NATIVE_VITA)
        if (fogOn && fog.steps > 0)
            events.push_back({fog.order, -6}); // zFog reads depth: not on the Vita yet
#endif
        if (softShadows)
            events.push_back({softOrder, -3});
        for (uint32_t order : copyOrders)
            events.push_back({order, -4}); // water and haze at the same layer share one capture
#if !defined(PS2X_NATIVE_VITA) // vitaGL framebuffers cannot share the picture's depth
        if (glowOn)
            events.push_back({glow.order, -2});
#endif
        if (bloomOn)
            events.push_back({bloom.order, -1});
#if defined(PS2X_NATIVE_VITA)
        else if (vitaBloom)
            events.push_back({bloom.order, -8});
#endif
        else
            bloomHistory = gsBloomHistory = false;
#if defined(PS2X_NATIVE_GL_DESKTOP)
        if (solarFlare.enabled)
            events.push_back({20u, -9});
#endif
        for (size_t i = 0; i < blurs.size(); ++i)
            events.push_back({blurs[i].order, static_cast<int>(i)});
        std::stable_sort(events.begin(), events.end(), [](const Event &x, const Event &y) { return x.order < y.order; });
        static const bool eventLog = std::getenv("SOTC_GL_EVENT_LOG") != nullptr; // debugging: each frame's effects (layer:kind)
        if (eventLog)
        {
            std::string line;
            for (const Event &ev : events)
                line += " " + std::to_string(ev.order) + ":" + std::to_string(ev.blur);
            std::fprintf(stderr, "[gl:events] frame %llu draws %u%s\n", (unsigned long long)arenaFrame, static_cast<unsigned>(draws.size()), line.c_str());
        }
        // Mid-frame redraw (Tuning midFrameRedraw; the Vita's default): an
        // effect that reads the picture so far (water refraction, heat haze,
        // screen blur) gets it drawn again into a target of its own, before
        // the picture itself, which is then drawn in one go. Taking the
        // picture up again after drawing elsewhere lost it in Vita3K (what was
        // drawn before came back as an older frame; with the effects that add
        // light, the screen went white). Costs the draws below that layer a
        // second time, only in frames with such an effect.
        const float redrawMode = native_renderer::tuning().midFrameRedraw;
        bool redraw = redrawMode >= 1.5f ? native_renderer::inEmulator() : redrawMode >= 0.5f;
#if !defined(PS2X_NATIVE_VITA) && !defined(__ANDROID__)
        // Multiple captures need the live picture at each consumer layer.
        if (copyOrders.size() > 1u) redraw = false;
#endif
        if (redraw)
        {
            int k = 0, last = -1;
            uint32_t lastOrder = ~0u;
            static const bool share = !std::getenv("SOTC_GL_REDRAW_NOSHARE");
            for (Event &ev : events)
            {
#if !defined(PS2X_NATIVE_VITA) && !defined(__ANDROID__)
                // The prefix replays meshes only. Later effects must read
                // the picture after preceding composites (DoF, fog, glow,
                // or a previous screen blur) have been applied.
                if (&ev != &events.front()) break;
#endif
                const bool water = ev.blur == -4 && haveRefraction && ev.order == 9u && waterFrom != 2;
                const bool haze = ev.blur == -4 &&
                    std::binary_search(screenCopyOrders.begin(), screenCopyOrders.end(), ev.order) && hazeFrom != 2;
                if (!(ev.blur >= 0 || water || haze))
                    continue;
                // Effects at the same layer read the same picture (the draws
                // before that layer): drawn again once for all of them
                // (SOTC_GL_REDRAW_NOSHARE=1: once each, as before).
                if (share && last >= 0 && ev.order == lastOrder)
                    ev.prefix = last;
                else
                {
                    if (k >= 3)
                        continue;
                    Target &pre = prefix[k];
#if defined(__ANDROID__)
                    // Every replay clears depth/stencil and only its colour
                    // survives. The main scene clears the shared image again.
                    if (!ensureAndroidTarget(pre, w, h, false, color.depth))
                        continue;
#else
                    if (!pre.texture)
                        makeTarget(pre, w, h, true);
#endif
                    boundFbo = ~0u;
                    pass(pre, false, 0, ev.order, false);
#if defined(__ANDROID__)
                    discardDepthStencil(pre);
#endif
                    ev.prefix = last = k++;
                    lastOrder = ev.order;
                }
                Target &pre = prefix[ev.prefix];
                auto small = [&](Target &to) // the PS2's: 256 x 256, blurred once through 128 x 128
                {
#if defined(__ANDROID__)
                    if (!ensureAndroidTarget(to, 256u, 256u) || !ensureAndroidTarget(refractionHalf, 128u, 128u))
                        return false;
#endif
#if defined(__linux__) && !defined(__ANDROID__)
                    traceWaterCopy("prefix-source", pre, nullptr, ev.order);
#endif
                    copy(pre, to);
#if defined(__linux__) && !defined(__ANDROID__)
                    traceWaterCopy("prefix-256", to, &pre, ev.order);
#endif
                    copy(to, refractionHalf);
#if defined(__linux__) && !defined(__ANDROID__)
                    traceWaterCopy("prefix-128", refractionHalf, &to, ev.order);
#endif
                    copy(refractionHalf, to);
#if defined(__linux__) && !defined(__ANDROID__)
                    traceWaterCopy("prefix-restored-256", to, &refractionHalf, ev.order);
#endif
                    return true;
                };
                if (water)
                {
                    if (enhancedWater)
                        copyWaterRefraction(pre);
                    else if (waterFrom == 0)
                    {
                        if (!small(refraction))
                        {
                            ev.prefix = -1; // the live capture can still use an unfiltered copy
                            continue;
                        }
                        waterSource = refraction.texture;
                    }
                    else
                        waterSource = pre.texture;
                }
                if (haze)
                {
                    if (hazeFrom == 0)
                    {
                        Target &to = hazeSmall[ev.prefix];
#if !defined(__ANDROID__)
                        if (!to.texture) makeTarget(to, 256, 256, false);
#endif
                        if (!small(to))
                        {
                            ev.prefix = -1;
                            continue;
                        }
                    }
                    hazeSourceTextures[ev.order] = hazeFrom == 0 ? hazeSmall[ev.prefix].texture : pre.texture;
                }
            }
        }
        uint32_t from = 0;
        bool loaded = false;
        for (const Event &ev : events)
        {
            if (ev.prefix >= 0 && ev.blur == -4)
                continue; // its copies are made
            pass(color, false, from, ev.order, loaded);
            loaded = true;
            from = ev.order;
            if (ev.blur == -8)
                bloomMask();
#if defined(PS2X_NATIVE_GL_DESKTOP)
            else if (ev.blur == -9)
                drawPalSolarFlare();
#endif
            else if (ev.blur == -6)
                doFog();
            else if (ev.blur == -5)
                doDof();
            else if (ev.blur == -4)
                doRefraction(ev.order);
            else if (ev.blur == -3)
                doShadow();
            else if (ev.blur == -2)
            {
                doGlow();
                from = glow.order + 1u; // drawn apart
            }
            else if (ev.blur < 0)
                doBloom();
            else
                doBlur(blurs[static_cast<size_t>(ev.blur)], ev.prefix >= 0 ? &prefix[ev.prefix] : nullptr);
        }
        pass(color, false, from, ~0u, loaded);
#if defined(__ANDROID__)
        // Geometry and depth-based effects are complete. The remaining passes
        // only sample colour; the next frame clears depth and stencil.
        discardDepthStencil(color);
#endif
        const bool bloomAdd = keepAlpha;
        keepAlpha = false;
        if (bloomAdd)
        {
            // The mask (alpha) reduced 4 x 4 in the mask colour, blurred,
            // over last frame's at the game's temporal share (bloomTex[2]),
            // added by the next frame's bloomMask.
            useQuad(11);
            const float texel[4] = {1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height), 0, 0};
            glUniform4fv(uniform(false, "uSize"), 1, texel);
            const float maskColour[4] = {bloom.maskColor[0], bloom.maskColor[1], bloom.maskColor[2], 1};
            bindTexture(0, color.texture);
            quad(bloomTex[0], 11, QuadBlend::None, nullptr, maskColour);
            const int rounds = std::clamp(static_cast<int>(native_renderer::tuning().bloomRounds + 0.5f), 1, 8);
            blur(rounds, native_renderer::tuning().bloomSpread);
            const float amount[4] = {bloomHistory ? 1.0f - bloom.temporal : 1.0f, 0, 0, 0};
            bindTexture(0, bloomTex[0].texture);
            bindTexture(1, bloomTex[2].texture);
            quad(bloomTex[1], 2, QuadBlend::None, amount);
            std::swap(bloomTex[1], bloomTex[2]);
            bloomHistory = true;
        }
#if defined(__ANDROID__)
        // Feedback draws can appear without warning on the next frame, and
        // save states also need this image even when no draw sampled it.
        if (ensureAndroidTarget(previous, w, h))
#else
        if (previous.fbo)
#endif
        {
            copy(colorPlain, previous);
            previousReady = true;
        }
        static const bool alphaTrace = std::getenv("SOTC_ALPHA_DEPTH_TRACE") != nullptr;
        static uint32_t alphaTraceRows = 0;
        if (alphaTrace && arenaFrame % 60u == 0u && alphaTraceRows++ < 120u)
            std::fprintf(stderr, "[alpha-depth] frame=%llu mixed_triangles=%u range_draws=%u extra_depth_draws=%u offscreen_mixed_triangles=%u\n",
                         static_cast<unsigned long long>(arenaFrame), alphaSplitTriangles, alphaRangeDraws, alphaDepthDraws, alphaCulledTriangles);
#if defined(__ANDROID__)
        calls.alphaRanges += alphaRangeDraws;
        calls.alphaDepth += alphaDepthDraws;
        calls.alphaSplit += alphaSplitTriangles;
#endif
        if (const auto &hook = native_renderer::detail::presentHook())
        {
            // The host shows a copy of its own: the next frame starts drawing
            // into `color` before the GPU has put this one on the screen.
            shownIndex ^= 1;
            copy(colorPlain, shownFrame[shownIndex]);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            boundFbo = boundProgram = ~0u;
            const uint64_t start = timed ? native_renderer::nowUs() : 0u;
            hook(shownFrame[shownIndex].texture, w, h);
            if (timed)
                stats.presentUs += native_renderer::nowUs() - start;
            return;
        }
#ifdef PS2X_NATIVE_GL_SHARED
        if (sharePresentation)
        {
            const uint64_t start = timed ? native_renderer::nowUs() : 0;
            const bool published = publishShared(w, h);
#if defined(PS2X_NATIVE_GL_DESKTOP) || defined(__ANDROID__)
            if (published)
                fenceFrame();
#endif
            if (timed)
            {
                stats.presentUs += native_renderer::nowUs() - start;
#if defined(__ANDROID__)
                stats.sharedPublishAttempted = true;
#endif
            }
            if (published)
                return;
        }
#endif
        // Read back, top row first (the GL picture is y-up).
        readbackPixels.resize(static_cast<size_t>(w) * h * 4u);
        glBindFramebuffer(GL_FRAMEBUFFER, color.fbo);
#if defined(__ANDROID__)
        const bool measureReadback = native_renderer::detail::androidFrameStatsEnabled();
#else
        constexpr bool measureReadback = false;
#endif
        const uint64_t start = (timed || measureReadback) ? native_renderer::nowUs() : 0u;
        glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE, readbackPixels.data());
        const uint64_t readback = (timed || measureReadback) ? native_renderer::nowUs() - start : 0u;
        if (timed)
            stats.readbackUs += readback;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        std::lock_guard<std::mutex> lock(output.mutex);
        output.pixels.resize(readbackPixels.size());
        const size_t row = static_cast<size_t>(w) * 4u;
        for (uint32_t y = 0; y < h; ++y)
            std::memcpy(output.pixels.data() + static_cast<size_t>(y) * row, readbackPixels.data() + static_cast<size_t>(h - 1u - y) * row, row);
        output.width = w;
        output.height = h;
#ifdef PS2X_NATIVE_GL_SHARED
        sharedLatest = -1;
#endif
        ++output.revision;
#if defined(__ANDROID__)
        if (measureReadback)
        {
            ++readbacks;
            readbackUs += readback;
        }
#endif
    }

    // The game thread's side of the renderer (every Backend call) and the
    // render thread. The game thread records a frame (its draws, per-frame
    // vertices and indices, skin palettes, effects, uploads) apart from the
    // one being drawn; endFrame hands it over and goes on with the next,
    // waiting only while the render thread still draws the one before (at
    // most one frame in flight). The render thread makes every GL call: the
    // uploads, the frame's passes, the present (the host's swap, with its
    // menus and overlays). Tuning renderThread off: endFrame also waits for
    // its own frame to be drawn (the timing of one thread).
    class GlBackend final : public native_renderer::detail::Backend
    {
    public:
        explicit GlBackend(Renderer *renderer) : r(renderer)
        {
            const auto mb = [](const char *name, double fallback)
            {
                const char *v = std::getenv(name);
                return static_cast<uint64_t>((v ? std::atof(v) : fallback) * 1048576.0);
            };
#if defined(PS2X_NATIVE_VITA)
            // vitaGL's GPU pools (112 MB CDRAM + ~100 MB of main RAM) also
            // hold the render targets and its own buffers; past them it takes
            // the newlib heap, which the game needs (see evictKept).
            m_cacheBudget = mb("SOTC_GL_CACHE_MB", 96.0);
            m_heapHigh = mb("SOTC_GL_HEAP_MB", 104.0);
            m_heapLimit = static_cast<uint64_t>(_newlib_heap_size_user) - mb("SOTC_GL_HEAP_RESERVE_MB", 12.0);
            m_flushBytes = mb("SOTC_GL_UPLOAD_FLUSH_MB", 8.0);
            m_memLog = true;
#elif defined(__ANDROID__)
            const long pages = sysconf(_SC_PHYS_PAGES), pageBytes = sysconf(_SC_PAGESIZE);
            const uint64_t physicalBytes = pages > 0 && pageBytes > 0 ? static_cast<uint64_t>(pages) * pageBytes : 0u;
            const auto policy = native_renderer::detail::androidGlMemoryPolicy(
                physicalBytes, std::getenv("SOTC_GL_CACHE_MB"), std::getenv("SOTC_GL_UPLOAD_FLUSH_MB"));
            m_cacheBudget = policy.cacheBudget;
            m_flushBytes = policy.uploadBatchBytes;
            m_uploadLimit = policy.uploadLimit;
            m_heapHigh = mb("SOTC_GL_HEAP_MB", 0.0);
            m_memLog = std::getenv("SOTC_GL_MEM_LOG") || std::getenv("SOTC_GL_CACHE_LOG");
#else
            m_cacheBudget = mb("SOTC_GL_CACHE_MB", 0.0);
            if (!m_cacheBudget)
                m_cacheBudget = ~0ull;
            m_heapHigh = mb("SOTC_GL_HEAP_MB", 0.0);
            m_heapLimit = 0;
            m_flushBytes = mb("SOTC_GL_UPLOAD_FLUSH_MB", 64.0);
            m_memLog = std::getenv("SOTC_GL_MEM_LOG") || std::getenv("SOTC_GL_CACHE_LOG");
#endif
            m_startUs = native_renderer::nowUs();
        }

        ~GlBackend() override
        {
            {
                std::lock_guard lock(m_mutex);
                m_stopping = true;
            }
            m_work.notify_all();
            if (m_worker.joinable())
                m_worker.join();
            delete r;
        }

        // Starts the render thread. makeCurrent: called there first (macOS:
        // the context becomes that thread's); initThere: the renderer is
        // built there too (else it was, on the caller: the Vita's CG compiler
        // needs the main thread's stack).
        bool start(std::function<void()> makeCurrent, bool initThere)
        {
#if defined(PS2X_NATIVE_VITA)
            // std::thread takes the pthread default stack (32 KB on the Vita).
            const unsigned int stackDefault = _pthread_stack_default_user;
            _pthread_stack_default_user = 512u * 1024u;
#endif
            m_worker = std::thread([this, makeCurrent = std::move(makeCurrent), initThere]
            {
                loop(makeCurrent, initThere);
#if defined(__ANDROID__)
                eglReleaseThread();
#elif defined(PS2X_NATIVE_GL_SHARED)
                glfwMakeContextCurrent(nullptr);
#endif
            });
#if defined(PS2X_NATIVE_VITA)
            _pthread_stack_default_user = stackDefault;
#endif
            std::unique_lock<std::mutex> lock(m_mutex);
            while (!m_started)
                waitForSignal(m_idle, lock);
            return m_initOk;
        }

        bool hasMesh(uint64_t id) override { return m_knownMeshes.count(id) != 0; }
        void uploadMesh(uint64_t id, const native_renderer::Vertex *vertices, uint32_t count, bool perFrame) override
        {
            if (perFrame && !noArena())
            {
                const uint32_t first = static_cast<uint32_t>(m_rec.arena.size());
                if (!m_rec.arena.append(vertices, count))
                {
                    ++m_skipped; // no room: this frame goes without it
                    return;
                }
                m_rec.frameMeshes.push_back({id, first, count, 0u, false});
                return;
            }
            const auto *from = reinterpret_cast<const uint8_t *>(vertices);
            if (!queue(Renderer::Upload::MeshKind, id, count, from, count * sizeof(native_renderer::Vertex)))
                return;
            if (!perFrame)
                m_knownMeshes.insert(id);
            flushIfLarge();
        }
        native_renderer::Vertex *frameMesh(uint32_t count) override
        {
            if (noArena())
                return Backend::frameMesh(count);
            m_pendingFirst = m_rec.arena.size();
            m_pendingIndexFirst = m_rec.indexArena.size();
            return m_rec.arena.grow(count);
        }
        uint32_t *frameMeshIndices(uint32_t count, uint32_t &base) override
        {
            if (noArena())
                return Backend::frameMeshIndices(count, base);
            base = static_cast<uint32_t>(m_pendingFirst);
            m_rec.indexArena.count = m_pendingIndexFirst;
            return m_rec.indexArena.grow(count);
        }
        void commitFrameMesh(uint64_t id, uint32_t count, uint32_t indexCount) override
        {
            if (noArena())
            {
                Backend::commitFrameMesh(id, count, indexCount);
                return;
            }
            m_rec.frameMeshes.push_back({id, static_cast<uint32_t>(m_pendingFirst), indexCount ? indexCount : count, static_cast<uint32_t>(m_pendingIndexFirst),
                                         indexCount != 0u});
            m_rec.arena.count = m_pendingFirst + count; // the room not used goes back
            m_rec.indexArena.count = m_pendingIndexFirst + indexCount;
        }
        void cancelFrameMesh() override
        {
            if (noArena())
                return;
            m_rec.arena.count = m_pendingFirst;
            m_rec.indexArena.count = m_pendingIndexFirst;
        }
        bool canSkin() override { return r->skinProgram != 0; } // set once by init
        void uploadSkinnedMesh(uint64_t id, const native_renderer::SkinVertex *vertices, uint32_t count, const uint32_t *indices, uint32_t indexCount) override
        {
            const auto *from = reinterpret_cast<const uint8_t *>(vertices);
            Renderer::Upload *u = queue(Renderer::Upload::SkinnedKind, id, count, from, count * sizeof(native_renderer::SkinVertex), indexCount * 4u);
            if (!u)
                return;
            try
            {
                u->indices.assign(indices, indices + indexCount);
            }
            catch (const std::bad_alloc &)
            {
                const uint64_t uploadBytes = u->bytes.size() + indexCount * 4u;
                m_recUploadBytes -= uploadBytes;
                m_rec.uploads.pop_back();
#if defined(__ANDROID__)
                const std::lock_guard lock(m_mutex);
                m_stagedUploadBytes -= uploadBytes;
#endif
                ++m_skipped;
                return;
            }
            m_knownMeshes.insert(id);
            flushIfLarge();
        }
        uint32_t framePalette(const float *qwords, uint32_t count) override
        {
            const size_t at = m_rec.palettes.size();
            m_rec.palettes.insert(m_rec.palettes.end(), qwords, qwords + count * 4u);
            return static_cast<uint32_t>(at / 4u) + 1u;
        }
        void rewriteFramePalette(uint32_t handle, const float *qwords, uint32_t count) override
        {
            if (!handle || !qwords || !count || count > native_renderer::kSkinPaletteQwords)
                return;
            // Check qword offsets before multiplying, including on 32-bit hosts.
            // Only the game thread's recording buffer is mutable here; the
            // render thread owns a separate frame after submission.
            const size_t at = static_cast<size_t>(handle - 1u);
            const size_t available = m_rec.palettes.size() / 4u;
            if (at <= available && count <= available - at)
                std::memcpy(m_rec.palettes.data() + at * 4u, qwords, static_cast<size_t>(count) * 16u);
        }
        bool hasTexture(uint64_t id) override { return m_knownTextures.count(id) != 0; }
        void uploadTexture(uint64_t key, uint32_t width, uint32_t height, const uint8_t *rgba, uint32_t levels) override
        {
            if (!width || !height)
                return;
            levels = std::max(1u, levels);
            size_t bytes = 0;
            for (uint32_t level = 0, w = width, h = height; level < levels; ++level)
            {
                bytes += static_cast<size_t>(w) * h * 4u;
                w = std::max(1u, w / 2u);
                h = std::max(1u, h / 2u);
            }
            Renderer::Upload *u = queue(Renderer::Upload::TextureKind, key, 0u, rgba, bytes);
            if (!u)
                return; // not known: asked for again next time
            u->width = width;
            u->height = height;
            u->levels = levels;
            m_knownTextures.insert(key);
            flushIfLarge();
        }
        void beginFrame() override { clearFrame(); }
        void draw(uint64_t mesh, const float clip[16], const native_renderer::DrawState &state, float nearClip) override
        {
            m_rec.draws.emplace_back(mesh, clip, state, nearClip);
        }
        void setFog(const native_renderer::Fog &fog) override { m_rec.fog = fog; }
        void setBloom(const native_renderer::Bloom &bloom) override { m_rec.bloom = bloom; }
        void addScreenBlur(const native_renderer::ScreenBlur &blur) override { m_rec.blurs.push_back(blur); }
        void setGlowComposite(const native_renderer::GlowComposite &glow) override { m_rec.glow = glow; }
        void setDepthOfField(const native_renderer::DepthOfField &dof) override { m_rec.dof = dof; }
        void endFrame(uint32_t width, uint32_t height) override
        {
            const bool timed = native_renderer::tuning().frameLog;
#if defined(PS2X_NATIVE_GL_DESKTOP)
            static const bool logSlowWorker = std::getenv("PS2X_STATS") != nullptr;
#else
            constexpr bool logSlowWorker = false;
#endif
            const bool measureWorker = timed || logSlowWorker;
            const uint64_t start = (measureWorker || m_measureAndroidFrames) ? native_renderer::nowUs() : 0u;
            std::unique_lock<std::mutex> lock(m_mutex);
            {
#if defined(__ANDROID__)
                ps2x::android::hint::IdleScope hintIdle;
#endif
                waitIdle(lock);
            }
            const uint64_t waitEnd = measureWorker ? native_renderer::nowUs() : 0u;
            const uint64_t waitedPrevious = waitEnd ? waitEnd - start : 0u;
            const auto previous = r->stats;
            const uint32_t previousWidth = m_width, previousHeight = m_height;
            // The render thread waits: what it holds changes hands. What the
            // last frame drawn cost goes into this frame's counters.
            if (timed)
            {
                native_renderer::FrameCounters &c = native_renderer::frameCounters();
                c.renderUs += r->stats.renderUs;
                c.readbackUs += r->stats.readbackUs;
                c.presentUs += r->stats.presentUs;
                c.targets += r->stats.targets;
            }
            r->stats = {};
            std::swap(r->draws, m_rec.draws);
            std::swap(r->arena, m_rec.arena);
            std::swap(r->indexArena, m_rec.indexArena);
            std::swap(r->palettes, m_rec.palettes);
            std::swap(r->blurs, m_rec.blurs);
            r->uploads.swap(m_rec.uploads); // the render thread left its list empty
            r->frameMeshes.swap(m_rec.frameMeshes);
            r->fog = m_rec.fog;
            r->bloom = m_rec.bloom;
#if defined(PS2X_NATIVE_GL_DESKTOP)
            if (const auto *flare = std::exchange(stagedPalSolarFlare, nullptr))
                r->solarFlare = *flare;
            else
                r->solarFlare.enabled = r->solarFlare.resetHistory = r->solarFlare.fadeHistory = false;
            if (m_skipStateFrame)
                r->solarHistoryValid = false;
#endif
            r->glow = m_rec.glow;
            r->dof = m_rec.dof;
            r->hold = m_rec.hold || m_skipStateFrame;
            r->view = native_renderer::frameView.load(std::memory_order_relaxed);
            m_skipStateFrame = false;
            m_rec.hold = false;
            clearFrame();
            m_rec.uploads.clear();
            m_uploadPeak = std::max(m_uploadPeak, m_frameUploadBytes + m_recUploadBytes);
#if defined(__ANDROID__)
            m_submittedUploadBytes = m_recUploadBytes;
#endif
            m_frameUploadBytes = m_recUploadBytes = 0;
            evictKept();
            trimRecording();
            if (m_memLog && native_renderer::nowUs() >= m_nextMemLog)
            {
                m_nextMemLog = native_renderer::nowUs() + 5000000u;
                logMemory();
            }
            m_width = width;
            m_height = height;
            m_timed = measureWorker;
            m_queued = true;
            m_work.notify_one();
            const bool threaded = native_renderer::tuning().renderThread;
            const uint64_t handoff = timed ? native_renderer::nowUs() : 0u;
            if (!threaded)
                waitIdle(lock);
            if (timed)
            {
                native_renderer::FrameCounters &c = native_renderer::frameCounters();
                c.waitUs += waitedPrevious + (threaded ? 0u : native_renderer::nowUs() - handoff);
                c.submitUs += handoff - start - waitedPrevious;
                c.renderWorker = true;
                c.renderThread = threaded;
            }
            // These are wall-clock intervals, including time inside the driver.
            if (logSlowWorker && waitEnd >= m_nextSlowWorkerLog &&
                std::max(waitedPrevious, previous.renderUs + previous.presentUs + previous.readbackUs) >= 50000u)
            {
                m_nextSlowWorkerLog = waitEnd + 5000000u;
                lock.unlock();
                std::fprintf(stderr, "[native-gl-slow] internal=%ux%u queueWaitMs=%.2f workerRenderMs=%.2f "
                                     "workerPublishMs=%.2f workerReadbackMs=%.2f\n",
                             previousWidth, previousHeight, waitedPrevious / 1000.0, previous.renderUs / 1000.0,
                             previous.presentUs / 1000.0, previous.readbackUs / 1000.0);
            }
#if defined(__ANDROID__)
            if (m_measureAndroidFrames)
            {
                ++m_androidFrameStats.submitted;
                m_androidFrameStats.handoffUs += native_renderer::nowUs() - start;
            }
            if (lock.owns_lock())
                lock.unlock();
            ps2x::android::hint::reportFrame(); // the game thread's frame
#endif
        }
        bool resetStateFrame() override
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            waitIdle(lock);
            clearFrame(); m_rec.uploads.clear();
#if defined(__ANDROID__)
            m_stagedUploadBytes -= m_recUploadBytes;
#endif
            m_recUploadBytes = m_frameUploadBytes = 0;
            m_knownMeshes = {}; m_knownTextures = {};
            m_keepMeshes.clear(); m_keepTextures.clear();
            m_skipStateFrame = true;
            return true;
        }
        bool captureState(std::vector<uint8_t> &out, std::string &error) const override
        {
            return const_cast<GlBackend *>(this)->stateCommand([&] { return r->captureHistory(out, error); }, error);
        }
        bool validateState(const std::vector<uint8_t> &data, std::string &error) const override
        {
#if defined(_WIN32) || defined(__linux__)
            native_renderer::detail::HistoryState state;
            return native_renderer::detail::decodeHistoryState(data, state, error);
#else
            (void)data; error = "Temporal history snapshots are unavailable on this platform."; return false;
#endif
        }
        bool restoreState(const std::vector<uint8_t> &data, std::string &error) override
        {
            native_renderer::detail::HistoryState state;
            if (!validateState(data, error) || !native_renderer::detail::decodeHistoryState(data, state, error)) return false;
            return stateCommand([&] { return r->restoreHistory(state, error); }, error);
        }
        void finishFrames() override
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            waitIdle(lock);
        }
        bool timesItself() override { return true; }
        void holdFrame() override { m_rec.hold = true; }
        native_renderer::FrameRead readFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t *seen) override
        {
#ifdef PS2X_NATIVE_GL_SHARED
            {
                const std::lock_guard lock(r->output.mutex);
                const auto revision = r->output.revision;
                if (r->sharedLatest < 0 || r->pixelRevision == revision || (seen && *seen == revision))
                    return r->output.readLocked(rgba, width, height, seen);
            }
            // Screenshots and explicit captures still receive the full RGBA
            // frame. Only the worker can read its framebuffer object.
            auto result = native_renderer::FrameRead::Missing;
            std::string error;
            stateCommand([&] {
                const std::lock_guard lock(r->output.mutex);
                const auto revision = r->output.revision;
                if (r->sharedLatest >= 0 && r->pixelRevision != revision && (!seen || *seen != revision))
                    r->captureSharedPixels();
                result = r->output.readLocked(rgba, width, height, seen);
                return true;
            }, error);
            return result;
#else
            return r->output.read(rgba, width, height, seen);
#endif
        }

#ifdef PS2X_NATIVE_GL_SHARED
        native_renderer::FrameRead readPresentationFrame(native_renderer::PresentationFrame &frame,
            std::vector<uint8_t> &rgba, uint64_t &revision, bool waitForFreshFrame) override
        {
            using native_renderer::FrameRead;
#if !defined(__ANDROID__)
            static const bool allowWait = [] {
                if (const char *value = std::getenv("SOTC_NATIVE_SHARED_WAIT"))
                    return value[0] != '0';
#if defined(_WIN32)
                return false;
#else
                return true;
#endif
            }();
            const bool useBuffer = r->bufferPresentation && waitForFreshFrame &&
                                   (!r->bufferAt30 || native_renderer::tuning().frameCap30);
#else
            constexpr bool allowWait = true;
            const auto acquireStarted = m_measureAndroidFrames ? native_renderer::nowUs() : 0u;
#endif
            GLsync ready = nullptr;
            {
                std::unique_lock lock(r->output.mutex);
                frame = {};
                // A short wait lets an imminent publication replace a repeat.
                if (allowWait && waitForFreshFrame &&
#if !defined(__ANDROID__)
                    (!r->bufferPresentation || r->bufferAt30) &&
#endif
                    r->sharedLatest >= 0 && r->output.revision == revision)
                {
                    const auto start = native_renderer::nowUs();
                    const bool arrived = r->sharedFramePublished.wait_for(lock, std::chrono::milliseconds(2), [&] {
                        return r->output.revision != revision;
                    });
                    frame.waitUs = native_renderer::nowUs() - start;
                    frame.wait = arrived ? native_renderer::PresentationWait::FrameArrived
                                         : native_renderer::PresentationWait::TimedOut;
                }
                if (r->sharedLatest < 0)
                    return r->output.readLocked(rgba, frame.width, frame.height, &revision);
                auto *slot = &r->sharedSlots[r->sharedLatest];
#if !defined(__ANDROID__)
                if (useBuffer && revision != 0 &&
                    slot->revision - 1 > std::max(revision, r->bufferedAfter))
                {
                    // Preserve one fresh frame when two arrived between host
                    // swaps. Keeping that cushion absorbs the next late frame
                    // without waiting or building a multi-frame queue.
                    const uint64_t now = native_renderer::nowUs();
                    for (auto &candidate : r->sharedSlots)
                        if (!candidate.leased && desktop_video::canBufferFrame(candidate.revision, slot->revision, revision,
                                                                               r->bufferedAfter, now - candidate.publishedAt) &&
                            candidate.target.width == slot->target.width && candidate.target.height == slot->target.height)
                        {
                            slot = &candidate;
                            break;
                        }
                }
#endif
                frame.texture = slot->target.texture;
                frame.width = slot->target.width;
                frame.height = slot->target.height;
                frame.view = slot->view;
                if (revision == slot->revision && slot->leased)
                    return FrameRead::Unchanged;
                slot->leased = true;
                ready = std::exchange(slot->ready, nullptr);
                revision = slot->revision;
                m_presentationArrival = slot->publishedAt;
            }
#if defined(__ANDROID__)
            const auto acquired = m_measureAndroidFrames ? native_renderer::nowUs() : 0u;
            const bool hadReadyFence = ready != nullptr;
#endif
            if (ready)
            {
                glWaitSync(ready, 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(ready);
            }
#if defined(__ANDROID__)
            if (m_measureAndroidFrames)
            {
                const auto fenceSubmitUs = hadReadyFence ? native_renderer::nowUs() - acquired : 0u;
                const std::lock_guard lock(m_mutex);
                ++m_androidFrameStats.sharedAcquires;
                m_androidFrameStats.sharedAcquireUs += acquired - acquireStarted;
                if (hadReadyFence)
                {
                    ++m_androidFrameStats.readyFenceSubmissions;
                    m_androidFrameStats.readyFenceSubmitUs += fenceSubmitUs;
                }
            }
#endif
            return FrameRead::Updated;
        }

        bool waitPresentationFrame(uint64_t revision, uint32_t timeoutUs) override
        {
            std::unique_lock lock(r->output.mutex);
            return r->sharedFramePublished.wait_for(lock, std::chrono::microseconds(timeoutUs), [&] {
                return r->sharedLatest >= 0 && r->output.revision != revision;
            });
        }

        uint64_t presentationArrival() override { return m_presentationArrival; }

        void releasePresentationFrame(uint32_t texture) override
        {
            std::unique_lock lock(r->output.mutex);
            for (auto &slot : r->sharedSlots)
                if (slot.leased && slot.target.texture == texture)
                {
                    // The lease keeps this slot out of the producer's pool until
                    // the fence is flushed. Other slots can be published while
                    // the window context is inside the driver.
                    GLsync previous = std::exchange(slot.sampled, nullptr);
                    lock.unlock();
                    GLsync sampled = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                    if (previous)
                        glDeleteSync(previous);
                    if (sampled)
                        glFlush();
                    else
                        glFinish();
                    lock.lock();
                    slot.sampled = sampled;
                    slot.leased = false;
                    return;
                }
        }

        bool sharedFrameReady() override
        {
            const std::lock_guard lock(r->output.mutex);
            return r->sharedLatest >= 0;
        }
#endif

#if defined(__ANDROID__)
        native_renderer::detail::AndroidFrameStats androidFrameStats() override
        {
            std::scoped_lock lock(m_mutex, r->output.mutex);
            auto stats = m_androidFrameStats;
            stats.published = r->output.revision;
            stats.readbacks = r->readbacks;
            stats.readbackUs = r->readbackUs;
            return stats;
        }
#endif

    private:
        bool stateCommand(std::function<bool()> work, std::string &error)
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            waitIdle(lock);
            if (!m_started || !m_initOk) { error = "Native RenderThread is unavailable."; return false; }
            bool success = false;
            m_stateCommand = [&] {
                try { success = work(); }
                catch (const std::exception &exception) { error = std::string("Native state operation failed: ") + exception.what(); }
                catch (...) { error = "Native state operation failed."; }
            };
            m_work.notify_one();
            waitIdle(lock);
            return success;
        }
        // vitaGL is one GL for every thread: the host and this take turns.
        struct Lock
        {
#if defined(PS2X_NATIVE_VITA)
            std::lock_guard<std::recursive_mutex> guard{ps2xVitaGlMutex()};
#endif
        };
        static bool noArena()
        {
            static const bool on = std::getenv("SOTC_GL_NOARENA") != nullptr; // debugging: one buffer per mesh
            return on;
        }

        // The frame the game thread is making (Renderer has the same fields
        // for the frame being drawn; endFrame swaps them).
        struct Recording
        {
            std::vector<Draw> draws;
            Renderer::Arena<native_renderer::Vertex> arena;
            Renderer::Arena<uint32_t> indexArena;
            std::vector<float> palettes;
            std::vector<native_renderer::ScreenBlur> blurs;
            native_renderer::Fog fog;
            native_renderer::Bloom bloom;
            native_renderer::GlowComposite glow;
            native_renderer::DepthOfField dof;
            bool hold = false;
            std::vector<Renderer::Upload> uploads; // kept until handed over (uploads come between frames too)
            std::vector<Renderer::FrameMesh> frameMeshes;
        };

        void clearFrame()
        {
            m_rec.draws.clear();
            m_rec.arena.clear();
            m_rec.indexArena.clear();
            m_rec.palettes.clear();
            m_rec.blurs.clear();
            m_rec.frameMeshes.clear();
        }

        // An upload with its own copy of the data (the caller's buffer is
        // reused at once). nullptr when the heap has no room for it (the
        // caller does not count it as uploaded: it is asked for again).
        Renderer::Upload *queue(Renderer::Upload::Kind kind, uint64_t id, uint32_t count, const uint8_t *data, size_t bytes, size_t extra = 0)
        {
            if (m_heapLimit && m_heap + m_recUploadBytes + bytes + extra > m_heapLimit)
            {
                m_heap = heapUsed(); // the last reading may be old
                if (m_heap + m_recUploadBytes + bytes + extra > m_heapLimit)
                {
                    ++m_skipped;
                    return nullptr;
                }
            }
            const uint64_t uploadBytes = static_cast<uint64_t>(bytes) + extra;
#if defined(__ANDROID__)
            reserveUploadBytes(uploadBytes);
#endif
            bool added = false;
            try
            {
                m_rec.uploads.emplace_back();
                added = true;
                Renderer::Upload &u = m_rec.uploads.back();
                u.kind = kind;
                u.id = id;
                u.count = count;
                u.bytes.assign(data, data + bytes);
            }
            catch (const std::bad_alloc &)
            {
                if (added)
                    m_rec.uploads.pop_back();
#if defined(__ANDROID__)
                const std::lock_guard lock(m_mutex);
                m_stagedUploadBytes -= uploadBytes;
#endif
                ++m_skipped;
                return nullptr;
            }
            m_recUploadBytes += uploadBytes;
            return &m_rec.uploads.back();
        }

#if defined(__ANDROID__)
        void reserveUploadBytes(uint64_t bytes)
        {
            using native_renderer::detail::androidGlCanStageUpload;
            std::unique_lock lock(m_mutex);
            if (!androidGlCanStageUpload(m_stagedUploadBytes, bytes, m_uploadLimit))
            {
                // Submit the recording before waiting for bytes the worker cannot
                // free yet. Reserve the next payload before making its CPU copy.
                if (m_recUploadBytes)
                {
                    lock.unlock();
                    flushUploads();
                    lock.lock();
                }
                if (!androidGlCanStageUpload(m_stagedUploadBytes, bytes, m_uploadLimit))
                {
                    ++m_uploadCapWaits;
                    m_idle.wait(lock, [&] { return androidGlCanStageUpload(m_stagedUploadBytes, bytes, m_uploadLimit); });
                }
            }
            m_stagedUploadBytes += bytes;
            m_stagedUploadPeak = std::max(m_stagedUploadPeak, m_stagedUploadBytes);
        }
#endif

        // A scene load asks for hundreds of textures in one frame: each
        // copy waited in the queue until the hand-over (the frame being
        // recorded and the one drawn held up to ~2 x 30 MB). Past
        // m_flushBytes what is queued goes to the render thread at once, on
        // a list of its own (m_side) that it applies as soon as it is free
        // (before the next frame's draws), and the copies go. Android bounds
        // the payload across all lists and uses a single waiting side batch.
        // Elsewhere, backpressure starts above 4 x m_flushBytes on m_side.
        // SOTC_GL_FLUSH_WAIT=1 makes the submission synchronous.
        void flushIfLarge()
        {
            if (m_recUploadBytes >= m_flushBytes)
                flushUploads();
        }
        void flushUploads()
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            static const bool waitOld = std::getenv("SOTC_GL_FLUSH_WAIT") != nullptr;
            if (waitOld)
            {
                waitIdle(lock);
                // The render thread is idle: the frame handed over is drawn, its
                // upload list empty.
                r->uploads.swap(m_rec.uploads);
                m_rec.uploads.clear();
#if defined(__ANDROID__)
                m_submittedUploadBytes = m_recUploadBytes;
#endif
                m_uploadsOnly = true;
                m_queued = true;
                m_work.notify_one();
                waitIdle(lock);
            }
            else
            {
#if defined(__ANDROID__)
                // One side batch can wait while the worker handles the previous
                // batch or frame. Swapping keeps all payloads on a single list.
                m_idle.wait(lock, [&] { return m_side.empty(); });
                m_rec.uploads.swap(m_side);
#else
                while (m_sideBytes > 4u * m_flushBytes)
                    waitForSignal(m_idle, lock);
                for (Renderer::Upload &u : m_rec.uploads)
                    m_side.push_back(std::move(u));
                m_rec.uploads.clear();
#endif
                m_sideBytes += m_recUploadBytes;
                m_work.notify_one();
            }
            m_frameUploadBytes += m_recUploadBytes;
            m_recUploadBytes = 0;
            ++m_flushes;
        }

        // The recording's arenas and draw list grow to the largest frame and
        // kept that size: given back when the last ~600 frames needed less
        // than half (a scene's peak does not stay for the rest of the run).
        void trimRecording()
        {
            m_vertexPeak = std::max(m_vertexPeak, r->arena.size());
            m_indexPeak = std::max(m_indexPeak, r->indexArena.size());
            m_drawPeak = std::max(m_drawPeak, r->draws.size());
            if (++m_trimFrames >= 600u)
            {
                m_vertexPeakPrev = m_vertexPeak;
                m_indexPeakPrev = m_indexPeak;
                m_drawPeakPrev = m_drawPeak;
                m_vertexPeak = m_indexPeak = m_drawPeak = 0;
                m_trimFrames = 0;
            }
            const size_t vertices = std::max(m_vertexPeak, m_vertexPeakPrev), indices = std::max(m_indexPeak, m_indexPeakPrev),
                         draws = std::max(m_drawPeak, m_drawPeakPrev);
            if (m_rec.arena.capacity > vertices * 2u + 65536u)
                m_rec.arena.trim(vertices + vertices / 4u + 4096u);
            if (m_rec.indexArena.capacity > indices * 2u + 65536u)
                m_rec.indexArena.trim(indices + indices / 4u + 4096u);
            if (m_rec.draws.capacity() > draws * 2u + 1024u)
            {
                std::vector<Draw>().swap(m_rec.draws);
                try
                {
                    m_rec.draws.reserve(draws + draws / 4u + 256u);
                }
                catch (const std::bad_alloc &)
                {
                }
            }
        }

        // [gl:mem] every 5 s (the Vita; SOTC_GL_MEM_LOG elsewhere): what each
        // pool holds, next to the heap. GPU: textures and kept meshes (vitaGL's
        // pools; "in heap": vitaGL had to put them in the newlib heap). Host:
        // uploads waiting (the most one frame queued), the frame arenas and
        // draw lists (both frames), the hooks' skinned packets (bind poses).
        void logMemory()
        {
            // The working set: drawn in the last 120 frames (what a budget
            // could not evict).
            const uint64_t recent = r->arenaFrame > 120u ? r->arenaFrame - 120u : 0u;
            uint32_t kept = 0;
            uint64_t recentBytes = 0;
            for (const auto &m : r->meshes)
                if (!m.second.dynamic)
                {
                    ++kept;
                    recentBytes += m.second.used >= recent ? m.second.bytes : 0u;
                }
            for (const auto &t : r->textures)
                recentBytes += t.second.used >= recent ? t.second.bytes : 0u;
            const uint64_t skinnedPackets = native_renderer::frontendMemory();
            const double MB = 1048576.0;
            const uint64_t arenas = r->arena.bytes() + r->indexArena.bytes() + m_rec.arena.bytes() + m_rec.indexArena.bytes();
            const uint64_t lists = (r->draws.capacity() + m_rec.draws.capacity()) * sizeof(Draw) + (r->palettes.capacity() + m_rec.palettes.capacity()) * sizeof(float);
            m_heap = heapUsed();
            std::fprintf(stderr,
                         "[gl:mem] t=%.0f heap %.1f MB | textures %u %.1f MB (in heap %.1f) | meshes %u %.1f MB (skinned %.1f) | drawn in 120 frames %.1f MB, budget %.0f MB | "
                         "uploads peak %.1f MB a frame, flushes %u | "
#if defined(__ANDROID__)
                         "staged peak %.1f MB, batch %.1f MB, limit %.1f MB, cap waits %u | "
#endif
                         "arenas %.1f MB, draw lists %.1f MB | hooks' skinned packets %.1f MB | "
                         "evicted aged %u, budget %u (%.1f MB), pressure %u (%.1f MB) | skipped %u\n",
                         (native_renderer::nowUs() - m_startUs) / 1e6, m_heap / MB, static_cast<unsigned>(r->textures.size()), r->textureBytes / MB,
                         r->textureHeapBytes / MB, kept, r->meshBytes / MB, r->skinnedBytes / MB, recentBytes / MB, m_cacheBudget == ~0ull ? 0.0 : m_cacheBudget / MB,
                         m_uploadPeak / MB, m_flushes,
#if defined(__ANDROID__)
                         m_stagedUploadPeak / MB, m_flushBytes / MB, m_uploadLimit / MB, m_uploadCapWaits,
#endif
                         arenas / MB, lists / MB, skinnedPackets / MB, m_evictedAged, m_evictedBudget,
                         m_evictedBudgetBytes / MB, m_evictedPressure, m_evictedPressureBytes / MB, m_skipped);
            m_uploadPeak = 0;
            m_flushes = m_evictedAged = m_evictedBudget = m_evictedPressure = m_skipped = 0;
            m_evictedBudgetBytes = m_evictedPressureBytes = 0;
#if defined(__ANDROID__)
            m_stagedUploadPeak = m_stagedUploadBytes;
            m_uploadCapWaits = 0;
#endif
        }

        // Ids hash a model's or a texture's content: when the game loads another
        // area into the same memory, the old ones are never asked for again (the
        // title's demo filled the Vita's 160 MB in ~12 min). What no frame drew
        // for 1800 frames goes; drawn again, the frontend uploads it anew
        // (hasMesh false). Sooner when the textures and kept meshes pass
        // m_cacheBudget: the least recently drawn first, unused for
        // kBudgetAge frames at least, down to 7/8 of the budget. Sooner still
        // when the host heap passes m_heapHigh: all unused for kPressureAge
        // frames. On the Vita the budget keeps vitaGL inside its GPU pools: a
        // scene change kept the last area's textures for ~1800 frames next
        // to the new one's (~100 MB), vitaGL put the rest in the newlib heap
        // (heap used 75 -> 145 MB) and the next allocation failed (72 min run).
        // Done at a hand-over, with the render thread waiting: the frame handed
        // over (its draws and uploads) keeps what it uses, and the game
        // thread's list of what is here loses the rest before it records the
        // next frame. The GL objects go on the render thread.
        void evictKept()
        {
            constexpr uint64_t kEvery = 256, kUnused = 1800, kBudgetAge = 120, kPressureAge = 30, kHeapEvery = 16;
            const uint64_t frame = r->arenaFrame + 1u; // the frame handed over
            if (m_heapHigh && frame % kHeapEvery == 0)
                m_heap = heapUsed();
            const bool aging = frame % kEvery == 0 && frame >= kUnused;
            const bool pressure = m_heapHigh && m_heap > m_heapHigh && frame >= m_nextPressure;
            uint64_t cached = r->textureBytes + r->meshBytes;
#if defined(__ANDROID__)
            // Plan for this frame's uploads before the worker allocates them.
            // The draw and upload sets below keep their live resources safe.
            cached += m_submittedUploadBytes;
#endif
            const bool overBudget = cached > m_cacheBudget && frame >= m_nextBudget;
            if (!aging && !pressure && !overBudget)
                return;
            m_keepMeshes.clear();
            m_keepTextures.clear();
            for (const Draw &d : r->draws)
            {
                m_keepMeshes.insert(d.mesh);
                if (d.state.texture)
                    m_keepTextures.insert(d.state.texture);
            }
            for (const Renderer::Upload &u : r->uploads)
                (u.kind == Renderer::Upload::TextureKind ? m_keepTextures : m_keepMeshes).insert(u.id);
            for (const Renderer::Upload &u : m_side) // flushed, not applied yet
                (u.kind == Renderer::Upload::TextureKind ? m_keepTextures : m_keepMeshes).insert(u.id);
            const uint64_t agedBefore = aging ? frame - kUnused : 0u;
            const uint64_t pressureBefore = pressure && frame > kPressureAge ? frame - kPressureAge : 0u;
            const uint64_t budgetBefore = overBudget && frame > kBudgetAge ? frame - kBudgetAge : 0u;
            const uint64_t oldest = std::max({agedBefore, pressureBefore, budgetBefore});
            m_candidates.clear();
            for (const auto &[id, m] : r->meshes)
                if (!m.dynamic && m.used < oldest && !m_keepMeshes.count(id))
                    m_candidates.push_back({m.used, id, m.bytes, false});
            for (const auto &[id, t] : r->textures)
                if (t.used < oldest && !m_keepTextures.count(id))
                    m_candidates.push_back({t.used, id, t.bytes, true});
            // Age/pressure eviction visits every eligible entry. Only the
            // budget pass stops at a byte target and needs oldest-first order.
            if (budgetBefore)
                std::sort(m_candidates.begin(), m_candidates.end(), [](const Candidate &a, const Candidate &b) { return a.used < b.used; });
            const uint64_t target = m_cacheBudget - m_cacheBudget / 8u;
            for (const Candidate &c : m_candidates)
            {
                const bool aged = c.used < agedBefore, pressed = c.used < pressureBefore, budget = c.used < budgetBefore && cached > target;
                if (!aged && !pressed && !budget)
                    continue;
                if (aged)
                    ++m_evictedAged;
                else if (pressed)
                {
                    ++m_evictedPressure;
                    m_evictedPressureBytes += c.bytes;
                }
                else
                {
                    ++m_evictedBudget;
                    m_evictedBudgetBytes += c.bytes;
                }
                cached -= c.bytes;
                if (c.texture)
                {
                    auto it = r->textures.find(c.id);
                    if (it->second.name)
                        r->deadTextures.push_back(it->second.name);
                    r->forget(it->second);
                    r->textures.erase(it);
                    m_knownTextures.erase(c.id);
                }
                else
                {
                    auto it = r->meshes.find(c.id);
#if PS2X_GL_MESH_POOL
                    r->releasePooled(it->second);
#endif
                    if (it->second.buffer)
                        r->deadBuffers.push_back(it->second.buffer);
                    if (it->second.indexBuffer)
                        r->deadBuffers.push_back(it->second.indexBuffer);
#if PS2X_GL_MESH_VAO
                    r->releaseVao(it->second);
#endif
                    r->forget(it->second);
                    r->meshes.erase(it);
                    m_knownMeshes.erase(c.id);
                }
            }
            // A scene that needs more than the budget: looked at again later
            // (not every frame); under pressure, after the next heap reading.
            if (overBudget && cached > m_cacheBudget)
                m_nextBudget = frame + 64u;
            if (pressure)
            {
                m_nextPressure = frame + kHeapEvery;
                m_rec.arena.trim(0);
                m_rec.indexArena.trim(0);
            }
        }

        void loop(const std::function<void()> &makeCurrent, bool initThere)
        {
            ThreadNaming::SetCurrentThreadName("RenderThread");
#if defined(_WIN32)
            ps2_load::setThreadSlot(ps2_load::kRender);
#endif
#if defined(PS2X_NATIVE_VITA)
            // A core of its own: the game thread keeps to the other two (ps2_runtime.cpp).
            sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_2);
#endif
            if (makeCurrent)
                makeCurrent();
            bool contextReady = true;
#if defined(__ANDROID__)
            contextReady = eglGetCurrentContext() != EGL_NO_CONTEXT;
#elif defined(PS2X_NATIVE_GL_DESKTOP)
            // GLFW leaves the worker without a current context if the bind fails.
            contextReady = glfwGetCurrentContext() != nullptr;
            if (!contextReady)
            {
                const char *description = nullptr;
                const int code = glfwGetError(&description);
                std::fprintf(stderr, "[native:gl] could not bind the render worker context (GLFW %d): %s\n",
                             code, description ? description : "no GLFW error description");
                std::fflush(stderr);
            }
#endif
            const bool ok = contextReady && (!initThere || r->init());
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_started = true;
                m_initOk = ok;
            }
            m_idle.notify_all();
            if (!ok)
                return;
            for (;;)
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                while (!m_queued && m_side.empty() && !m_stopping && !m_stateCommand)
                    waitForSignal(m_work, lock);
                if (m_stopping)
                {
#ifdef PS2X_NATIVE_GL_SHARED
                    lock.unlock();
                    r->destroySharedFrames();
#endif
                    return;
                }
                if (m_stateCommand)
                {
                    auto operation = std::move(m_stateCommand);
                    m_stateCommand = {};
                    m_busy = true;
                    lock.unlock();
                    { Lock gl; operation(); }
                    lock.lock();
                    m_busy = false;
                    m_idle.notify_all();
                    continue;
                }
                // Flushed uploads first (they were asked for before this frame's).
                if (!m_side.empty())
                {
                    m_sideApplying.swap(m_side);
                    [[maybe_unused]] const uint64_t bytes = std::exchange(m_sideBytes, 0u);
                    m_busy = true;
#if defined(PS2X_NATIVE_GL_SHARED)
                    // The queue has room again while these uploads are applied.
                    m_idle.notify_all();
#endif
                    lock.unlock();
                    {
                        Lock gl;
                        r->applyUploadList(m_sideApplying);
                    }
                    lock.lock();
#if defined(__ANDROID__)
                    m_stagedUploadBytes -= bytes;
                    m_idle.notify_all();
#endif
                    if (!m_queued)
                    {
                        m_busy = false;
                        m_idle.notify_all();
                        continue;
                    }
                }
                m_queued = false;
                m_busy = true;
                const uint32_t width = m_width, height = m_height;
                const bool timed = m_timed;
                const bool uploadsOnly = m_uploadsOnly; // flushUploads (SOTC_GL_FLUSH_WAIT)
                m_uploadsOnly = false;
#if defined(__ANDROID__)
                const uint64_t submittedUploadBytes = std::exchange(m_submittedUploadBytes, 0u);
#endif
                lock.unlock();
                const bool measure = timed || m_measureAndroidFrames;
                uint64_t elapsed = 0;
#if defined(__ANDROID__)
                const int64_t hintStart = uploadsOnly ? 0 : ps2x::android::hint::nowNs();
#endif
                {
                    Lock gl;
                    const uint64_t start = !uploadsOnly && measure ? native_renderer::nowUs() : 0u;
                    if (!uploadsOnly)
                        ++r->arenaFrame;
                    r->applyUploads();
#if defined(__ANDROID__)
                    if (submittedUploadBytes)
                    {
                        const std::lock_guard uploadLock(m_mutex);
                        m_stagedUploadBytes -= submittedUploadBytes;
                        m_idle.notify_all();
                    }
#endif
                    if (!uploadsOnly)
                    {
                        if (!r->hold) // held: the last picture stays on screen
                            r->render(width, height, measure);
                        r->evictUnused();
                        if (measure)
                            elapsed = native_renderer::nowUs() - start;
                        if (timed)
                            r->stats.renderUs += elapsed - r->stats.presentUs - r->stats.readbackUs;
                    }
                }
#if defined(__ANDROID__)
                if (hintStart)
                {
                    ps2x::android::hint::reportWork(ps2x::android::hint::nowNs() - hintStart);
                    auto &calls = r->calls;
                    ++calls.frames;
                    const uint64_t now = native_renderer::nowUs();
                    if (!r->nextCallLogUs)
                        r->nextCallLogUs = now + 5000000u;
                    else if (now >= r->nextCallLogUs)
                    {
                        const double frames = static_cast<double>(std::max<uint64_t>(calls.frames, 1u));
                        std::fprintf(stderr, "[gl-calls] frames=%llu per_frame: mesh_draws=%.0f quads=%.0f targets=%.0f vao_binds=%.0f "
                                     "records=%.0f alpha_ranges=%.0f alpha_depth=%.0f alpha_split_tris=%.0f fast_alpha=%d "
                                     "joinable=%.0f same_matrix=%.0f texture_binds=%.0f\n",
                                     static_cast<unsigned long long>(calls.frames), calls.meshDraws / frames, calls.quads / frames,
                                     calls.targets / frames, calls.vaos / frames, calls.records / frames, calls.alphaRanges / frames,
                                     calls.alphaDepth / frames, calls.alphaSplit / frames, alphaFastOrder() ? 1 : 0,
                                     calls.joinable / frames, calls.sameMatrix / frames, calls.textures / frames);
                        calls = {};
                        r->nextCallLogUs = now + 5000000u;
                    }
                }
#endif
                lock.lock();
#if defined(__ANDROID__)
                if (!uploadsOnly && m_measureAndroidFrames)
                {
                    ++m_androidFrameStats.rendered;
                    m_androidFrameStats.renderUs += elapsed - (timed ? r->stats.presentUs : 0u);
                    m_androidFrameStats.producerWorkUs += elapsed - r->stats.presentUs - r->stats.readbackUs;
                    if (r->stats.sharedPublishAttempted)
                    {
                        ++m_androidFrameStats.sharedPublishAttempts;
                        m_androidFrameStats.sharedPublishUs += r->stats.presentUs;
                    }
                }
#endif
                m_busy = false;
                m_idle.notify_all();
            }
        }

        Renderer *r;
        // The game thread's.
        Recording m_rec;
        native_renderer::IdSet m_knownMeshes, m_knownTextures; // what hasMesh / hasTexture answer
        size_t m_pendingFirst = 0, m_pendingIndexFirst = 0;
        // Memory (see evictKept, flushUploads, trimRecording, logMemory).
        struct Candidate
        {
            uint64_t used, id, bytes;
            bool texture;
        };
        std::vector<Candidate> m_candidates;
        std::unordered_set<uint64_t> m_keepMeshes, m_keepTextures;
        uint64_t m_cacheBudget = ~0ull, m_heapHigh = 0, m_heapLimit = 0, m_flushBytes = 0, m_heap = 0;
        uint64_t m_nextBudget = 0, m_nextPressure = 0;
        uint64_t m_recUploadBytes = 0, m_frameUploadBytes = 0, m_uploadPeak = 0;
        size_t m_vertexPeak = 0, m_indexPeak = 0, m_drawPeak = 0, m_vertexPeakPrev = 0, m_indexPeakPrev = 0, m_drawPeakPrev = 0;
        uint32_t m_trimFrames = 0;
        bool m_memLog = false;
        uint64_t m_startUs = 0, m_nextMemLog = 0;
        uint32_t m_flushes = 0, m_evictedAged = 0, m_evictedBudget = 0, m_evictedPressure = 0, m_skipped = 0;
        uint64_t m_evictedBudgetBytes = 0, m_evictedPressureBytes = 0;
        // The hand-over.
        // One condition each way. The desktop waits on work or capacity
        // changes, including the moment the worker takes a queued upload batch.
        std::thread m_worker;
        std::mutex m_mutex;
        std::condition_variable m_work, m_idle; // a frame handed over; the render thread idle
#if defined(__ANDROID__)
        uint64_t m_uploadLimit = 0;
        // Payload held by the recording, side queue, and worker, with m_mutex held.
        uint64_t m_stagedUploadBytes = 0, m_stagedUploadPeak = 0, m_submittedUploadBytes = 0;
        uint32_t m_uploadCapWaits = 0;
        const bool m_measureAndroidFrames = native_renderer::detail::androidFrameStatsEnabled();
        native_renderer::detail::AndroidFrameStats m_androidFrameStats;
#else
        static constexpr bool m_measureAndroidFrames = false;
#endif
        uint64_t m_presentationArrival = 0; // only the window thread uses it
        static void waitForSignal(std::condition_variable &signal, std::unique_lock<std::mutex> &lock)
        {
#if defined(PS2X_NATIVE_GL_SHARED)
            signal.wait(lock);
#else
            // Vita3K can lose a newlib pthread wake-up.
            signal.wait_for(lock, std::chrono::milliseconds(2));
#endif
        }
        void waitIdle(std::unique_lock<std::mutex> &lock)
        {
            while (m_queued || m_busy || !m_side.empty() || m_stateCommand)
                waitForSignal(m_idle, lock);
        }
        std::function<void()> m_stateCommand;
        bool m_started = false, m_initOk = false, m_stopping = false;
        bool m_skipStateFrame = false;
        bool m_timed = false;
        uint64_t m_nextSlowWorkerLog = 0;
        bool m_queued = false; // a frame handed over, not started yet
        bool m_busy = false;   // the render thread drawing
        bool m_uploadsOnly = false; // what is handed over is uploads alone (flushUploads, SOTC_GL_FLUSH_WAIT)
        std::vector<Renderer::Upload> m_side, m_sideApplying; // flushed uploads (flushUploads); the render thread's copy while it applies them
        uint64_t m_sideBytes = 0;
        uint32_t m_width = 0, m_height = 0;
    };
}

namespace native_renderer::detail
{
#if defined(PS2X_NATIVE_GL_DESKTOP)
    void stagePalSolarFlare(const PalSolarFlare *flare)
    {
        stagedPalSolarFlare = flare;
    }
#endif
    Backend *createGlBackend(std::function<void()> makeCurrent, bool sharePresentation)
    {
        auto *renderer = new Renderer();
#ifdef PS2X_NATIVE_GL_SHARED
        renderer->sharePresentation = sharePresentation;
#else
        (void)sharePresentation;
#endif
#if defined(PS2X_NATIVE_VITA)
        // Built here, on the main thread (the CG compiler needs its stack).
        if (!renderer->init())
        {
            delete renderer;
            return nullptr;
        }
        const bool initThere = false;
#else
        const bool initThere = true;
#endif
        auto *backend = new GlBackend(renderer);
        if (!backend->start(std::move(makeCurrent), initThere))
        {
            delete backend;
            return nullptr;
        }
        return backend;
    }
}

#endif
