// ROM-free regression for the Android renderer and GS captures. The Android
// workflow builds it with the GLES and GS backends and --wrap=glDrawArrays.
// Run via adb shell, with optional argument "cpu" to use the unshared path.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/native_renderer.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_android_runtime.h"
#include "native/native_backend.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
bool sharedGlesVisible = false;
bool mpegActive = false;
}

// Drive the Android host and movie signals without launching the activity.
void ps2x::android::setMaxAnisotropy(float) {}
bool ps2x::android::sharedGlesFrameVisible() { return sharedGlesVisible; }
namespace ps2_stubs { bool mpegPlaybackActive() { return mpegActive; } }

namespace
{
using native_renderer::DrawState;
using native_renderer::FrameRead;
using native_renderer::PresentationFrame;
using native_renderer::Vertex;
using Pixel = std::array<uint8_t, 4>;
constexpr GLsizei kDisjointVertices = 18;
std::atomic<bool> countAlphaDraws{false};
std::atomic<unsigned> alphaDraws{0};
std::atomic<unsigned> groupedAlphaDraws{0};
std::atomic<unsigned> wholeMeshAlphaDraws{0};
constexpr GLsizei kWholeMeshVertices = 21; // checkAlphaDepth's seven triangles

void require(bool ok, const char *label)
{
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", label);
    std::fflush(nullptr);
    std::_Exit(1);
}

void requireEgl(bool ok, const char *label)
{
    if (ok) return;
    std::fprintf(stderr, "EGL error 0x%x: ", eglGetError());
    require(false, label);
}

void requireGl(const char *label)
{
    const GLenum error = glGetError();
    if (error == GL_NO_ERROR) return;
    std::fprintf(stderr, "GL error 0x%x: ", error);
    require(false, label);
}

class EGLFixture
{
public:
    explicit EGLFixture(bool shared)
    {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        requireEgl(display != EGL_NO_DISPLAY, "get default EGL display");
        requireEgl(eglInitialize(display, nullptr, nullptr), "initialize EGL");
        const EGLint configAttributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        EGLConfig config;
        EGLint count = 0;
        requireEgl(eglChooseConfig(display, configAttributes, &config, 1, &count) && count == 1,
                   "choose GLES3 pbuffer config");
        const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        const EGLint surfaceAttributes[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        for (size_t i = 0; i < contexts.size(); ++i)
        {
            const EGLContext share = i == 1 && shared ? contexts[0] : EGL_NO_CONTEXT;
            contexts[i] = eglCreateContext(display, config, share, contextAttributes);
            requireEgl(contexts[i] != EGL_NO_CONTEXT, "create GLES context");
            surfaces[i] = eglCreatePbufferSurface(display, config, surfaceAttributes);
            requireEgl(surfaces[i] != EGL_NO_SURFACE, "create EGL pbuffer");
        }
        makeCurrent(0);
        std::printf("GL_RENDERER: %s\nGL_VERSION: %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
        native_renderer::setGlContext([this] { makeCurrent(1); }, shared);
    }

    ~EGLFixture()
    {
        native_renderer::shutdownGl();
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        for (size_t i = 0; i < contexts.size(); ++i)
        {
            eglDestroyContext(display, contexts[i]);
            eglDestroySurface(display, surfaces[i]);
        }
        eglTerminate(display);
    }

private:
    void makeCurrent(size_t index)
    {
        requireEgl(eglMakeCurrent(display, surfaces[index], surfaces[index], contexts[index]), "make GLES context current");
        glDisable(GL_DITHER);
    }

    EGLDisplay display{};
    std::array<EGLContext, 2> contexts{};
    std::array<EGLSurface, 2> surfaces{};
};

GLuint compile(GLenum stage, const char *source)
{
    const GLuint shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        std::fprintf(stderr, "%s\n", log);
    }
    require(ok, "compile shared frame sampling shader");
    return shader;
}

GLuint sampleSharedTexture(PresentationFrame frame)
{
    const GLuint vs = compile(GL_VERTEX_SHADER, R"GLSL(#version 300 es
        void main() {
            vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
            gl_Position = vec4(2.0 * p - 1.0, 0.0, 1.0);
        }
    )GLSL");
    const GLuint fs = compile(GL_FRAGMENT_SHADER, R"GLSL(#version 300 es
        precision highp float;
        uniform sampler2D sourceFrame;
        out vec4 pixel;
        void main() {
            pixel = texelFetch(sourceFrame, ivec2(gl_FragCoord.xy), 0);
        }
    )GLSL");
    const GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    require(linked, "link shared frame sampling program");
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLuint color, fbo, vao;
    glGenTextures(1, &color);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, frame.width, frame.height);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "complete consumer framebuffer");
    glBindTexture(GL_TEXTURE_2D, frame.texture);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "sourceFrame"), 0);
    glViewport(0, 0, frame.width, frame.height);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    requireGl("sample texture leased from the GLES render thread");
    glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo);
    glUseProgram(0);
    glDeleteProgram(program);
    return color;
}

void compareToDiagnostic(GLuint texture, uint32_t side, const std::vector<uint8_t> &diagnostic)
{
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "complete consumer read framebuffer");
    std::vector<uint8_t> sampled(diagnostic.size());
    glReadPixels(0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, sampled.data());
    requireGl("read consumer sample");
    for (size_t at = 0; at < sampled.size(); at += 4)
        require(std::equal(sampled.data() + at, sampled.data() + at + 3, diagnostic.data() + at) && sampled[at + 3] == 255,
                "shared sampling preserves the top-row-first RGB and makes alpha opaque");
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &texture);
}

constexpr float projection[] = {1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,0,0};
constexpr uint32_t kSide = 64;
constexpr Pixel upper{216, 48, 72, 63}, lower{32, 104, 192, 97};
uint64_t nextMesh = 1;

Vertex vertex(float x, float y, float w, Pixel color, float u = 0.0f)
{
    return {x * w, y * w, w, 0, 0, 1, u, 0.5f, color[0], color[1], color[2], color[3]};
}

void emit(const Vertex *vertices, uint32_t count, const DrawState &state)
{
    const auto id = nextMesh++;
    native_renderer::uploadMesh(id, vertices, count, true);
    native_renderer::draw(id, projection, state);
}

void finish(uint32_t side)
{
    native_renderer::endFrame(side, side);
    std::string error;
    if (!native_renderer::stateBarrier(error)) require(false, error.c_str());
}

void bands(uint32_t side, Pixel top, Pixel bottom)
{
    native_renderer::beginFrame();
    DrawState state;
    state.blend = native_renderer::Blend::Opaque;
    state.order = 2;
    const Vertex rows[] = {
        vertex(-1, -1, 2, bottom), vertex(1, -1, 2, bottom), vertex(1, 0, 2, bottom),
        vertex(-1, -1, 2, bottom), vertex(1, 0, 2, bottom), vertex(-1, 0, 2, bottom),
        vertex(-1, 0, 2, top), vertex(1, 0, 2, top), vertex(1, 1, 2, top),
        vertex(-1, 0, 2, top), vertex(1, 1, 2, top), vertex(-1, 1, 2, top),
    };
    emit(rows, 12, state);
    finish(side);
}

std::vector<uint8_t> diagnosticFrame(uint32_t side)
{
    std::vector<uint8_t> pixels;
    uint32_t w = 0, h = 0;
    require(native_renderer::latestFrame(pixels, w, h) && w == side && h == side && pixels.size() == side * side * 4,
            "read diagnostic RGBA from native backend");
    return pixels;
}

void pixelIs(const std::vector<uint8_t> &pixels, uint32_t side, uint32_t x, uint32_t y, Pixel expected, const char *label)
{
    const auto *actual = pixels.data() + (y * side + x) * 4;
    for (size_t c = 0; c < expected.size(); ++c)
        if (std::abs(int(actual[c]) - int(expected[c])) > 1)
        {
            std::fprintf(stderr, "pixel (%u, %u): expected (%u,%u,%u,%u), got (%u,%u,%u,%u)\n",
                         x, y, expected[0], expected[1], expected[2], expected[3], actual[0], actual[1], actual[2], actual[3]);
            require(false, label);
        }
}

void checkPresentation(bool shared)
{
    using native_renderer::PresentationWait;
    using native_renderer::detail::androidFrameStats;
    const auto before = androidFrameStats();
    uint64_t revision = 0;
    std::vector<uint8_t> pixels;
    PresentationFrame first;
    bands(kSide, upper, lower);
    require(native_renderer::sharedFrameReady() == shared, "native backend selects the configured presentation path");
    require(native_renderer::readPresentationFrame(first, pixels, revision, true) == FrameRead::Updated &&
                first.width == kSide && first.height == kSide && bool(first.texture) == shared &&
                first.wait == PresentationWait::NotRequested && first.waitUs == 0,
            "presenter acquires the first frame without waiting");
    const auto diagnostic = diagnosticFrame(kSide);
    pixelIs(diagnostic, kSide, 32, 0, {216, 48, 72, 126}, "diagnostic begins with the top band and real alpha");
    pixelIs(diagnostic, kSide, 32, kSide - 1, {32, 104, 192, 193}, "diagnostic ends with the bottom band and real alpha");
    require(shared ? pixels.empty() : pixels == diagnostic, "presenter only receives CPU pixels on the fallback path");
    PresentationFrame unchanged;
    const uint64_t firstRevision = revision;
    pixels.clear();
    require(native_renderer::readPresentationFrame(unchanged, pixels, revision, false) == FrameRead::Unchanged &&
                revision == firstRevision && unchanged.texture == first.texture && pixels.empty() &&
                unchanged.wait == PresentationWait::NotRequested && unchanged.waitUs == 0,
            "the same revision retains the presentation without waiting or copying");
    PresentationFrame waited;
    require(native_renderer::readPresentationFrame(waited, pixels, revision, true) == FrameRead::Unchanged &&
                revision == firstRevision && waited.texture == first.texture && pixels.empty(),
            "waiting with no new submission preserves the current frame and revision");
    require(shared ? waited.wait == PresentationWait::TimedOut && waited.waitUs > 0
                   : waited.wait == PresentationWait::NotRequested && waited.waitUs == 0,
            "only shared presentation waits for a fresh frame");
    const auto after = androidFrameStats();
    require(after.rendered == before.rendered + 1 &&
                after.sharedPublishAttempts == before.sharedPublishAttempts + shared &&
                after.sharedAcquires == before.sharedAcquires + shared &&
                after.readyFenceSubmissions == before.readyFenceSubmissions + shared,
            "one produced frame and one shared lease are counted without counting a repeated read");
    // The window keeps its picture on the panel and sleeps until the next one.
    const auto sleepStart = native_renderer::nowUs();
    require(!native_renderer::waitPresentationFrame(revision, 20000) && native_renderer::nowUs() - sleepStart >= 19000,
            "with nothing new the window sleeps for the whole refresh");
    if (!shared) return;
    {
        auto window = std::async(std::launch::async, [shown = revision] {
            const auto start = native_renderer::nowUs();
            return native_renderer::waitPresentationFrame(shown, 5000000) && native_renderer::nowUs() - start < 4000000;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        bands(kSide, upper, lower);
        require(window.get(), "a published frame wakes the window at once");
        require(native_renderer::waitPresentationFrame(revision, 0), "a frame already there needs no sleep");
    }

    for (const uint32_t side : {kSide, kSide + 16, kSide + 16})
    {
        bands(side, lower, upper);
        PresentationFrame latest;
        require(native_renderer::readPresentationFrame(latest, pixels, revision, true) == FrameRead::Updated &&
                    latest.texture && latest.texture != first.texture && latest.width == side && latest.height == side &&
                    pixels.empty() && latest.wait == PresentationWait::NotRequested && latest.waitUs == 0,
                "new publications and resize are acquired without waiting and keep the first lease intact");
        native_renderer::releasePresentationFrame(latest.texture);
    }
    const GLuint sampled = sampleSharedTexture(first);
    native_renderer::releasePresentationFrame(first.texture);
    // The worker can now reuse the lease even while the consumer draw is queued.
    bands(kSide, lower, upper);
    compareToDiagnostic(sampled, kSide, diagnostic);
}

void checkGsCapture(bool shared)
{
    GSCpuBackend gs;
    GSPresentationRequest request{};
    request.pmode = 1; // CRT1 enabled.
    request.dispfb1 = 1ull << 9; // One 64-pixel-wide GS framebuffer block.
    request.display1 = ((kSide - 1ull) << 32) | ((kSide - 1ull) << 44);
    request.skipIfUnchanged = true;
    native_renderer::setShown(true);

    bands(kSide, upper, lower);
    const auto readbacks = [] { return native_renderer::detail::androidFrameStats().readbacks; };
    const auto startupReads = readbacks();
    const auto startup = gs.Present(request);
    require(startup.width == kSide && startup.height == kSide, "GS captures a frame before the window handoff");
    require(readbacks() == startupReads + shared, "only shared frames need a deferred readback");

    uint64_t revision = 0;
    std::vector<uint8_t> pixels;
    PresentationFrame frame;
    require(native_renderer::readPresentationFrame(frame, pixels, revision) == FrameRead::Updated &&
                bool(frame.texture) == shared, "the window acquires the startup frame");
    sharedGlesVisible = true;

    bands(kSide, lower, upper);
    const auto presentReads = readbacks();
    require(static_cast<bool>(gs.Present(request)) == !shared, "only a ready shared frame skips the VBlank GS capture");
    require(readbacks() == presentReads, "the VBlank request triggers no extra readback");

    request.skipIfUnchanged = false;
    const auto explicitFrame = gs.Present(request);
    require(explicitFrame.width == kSide && explicitFrame.height == kSide, "explicit requests still capture the frame");
    pixelIs(explicitFrame.pixels, kSide, kSide / 2, 0, {32, 104, 192, 255}, "explicit GS capture has the latest picture");
    require(readbacks() == presentReads + shared, "the first explicit shared capture is counted");
    require(static_cast<bool>(gs.Present(request)) && readbacks() == presentReads + shared,
            "a second explicit capture reuses the pixels for the same publication");
    request.skipIfUnchanged = true;

    mpegActive = true;
    bands(kSide, upper, lower);
    require(static_cast<bool>(gs.Present(request)), "movie playback keeps VBlank captures");
    mpegActive = false;

    sharedGlesVisible = false;
    bands(kSide, lower, upper);
    require(static_cast<bool>(gs.Present(request)), "VBlank captures resume when the window stops presenting shared frames");
    native_renderer::releasePresentationFrame(frame.texture);
    native_renderer::setShown(false);
}

bool alphaBatchingEnabled()
{
    const char *value = std::getenv("SOTC_GL_ALPHA_BATCH");
    return !value || std::string_view(value) != "0";
}

bool alphaPhasesPaired()
{
    const char *value = std::getenv("SOTC_GL_ALPHA_PHASE_PAIR");
    return alphaBatchingEnabled() && (!value || std::string_view(value) != "0");
}

void checkAlphaDepth(bool probe)
{
    native_renderer::beginFrame();
    const uint8_t mixedAlpha[] = {128, 128, 128, 0, 128, 128, 128, 128};
    native_renderer::uploadTexture(1, 2, 1, mixedAlpha);
    const Pixel red{200, 0, 0, 128}, green{0, 180, 0, 128}, blue{0, 0, 220, 128};
    std::vector<Vertex> mixed;
    const auto triangle = [&](float x, float y, float size, float w, Pixel color, float u) {
        mixed.push_back(vertex(x, y, w, color, u));
        mixed.push_back(vertex(x + size, y, w, color, u));
        mixed.push_back(vertex(x, y + size, w, color, u));
    };
    // Six disjoint triangles are conservatively mixed because the texture has
    // both alpha values. The last triangle overlaps the first at greater depth.
    triangle(-0.22f, -0.22f, 0.64f, 2, red,   0.75f);
    triangle(-0.90f, -0.88f, 0.42f, 2, green, 0.25f);
    triangle( 0.51f, -0.88f, 0.38f, 2, red,   0.75f);
    triangle(-0.90f,  0.48f, 0.40f, 2, green, 0.25f);
    triangle( 0.51f,  0.49f, 0.38f, 2, red,   0.75f);
    triangle(-0.30f, -0.88f, 0.38f, 2, green, 0.25f);
    triangle(-0.24f, -0.24f, 0.68f, 3, green, 0.25f);
    DrawState state;
    state.texture = 1;
    state.clamp = 3;
    state.blend = native_renderer::Blend::Opaque;
    state.framebufferOnlyAlphaFail = true;
    state.alphaReference = 64;
    state.order = 2;
    emit(mixed.data(), mixed.size(), state);
    if (probe)
    {
        const Vertex marker[] = {vertex(-1, -1, 2.5f, blue), vertex(3, -1, 2.5f, blue), vertex(-1, 3, 2.5f, blue)};
        DrawState overlay;
        overlay.blend = native_renderer::Blend::Opaque;
        overlay.order = 3;
        emit(marker, 3, overlay);
    }
    alphaDraws = 0;
    groupedAlphaDraws = 0;
    wholeMeshAlphaDraws = 0;
    countAlphaDraws = true;
    finish(kSide);
    countAlphaDraws = false;
    const auto pixels = diagnosticFrame(kSide);
    pixelIs(pixels, kSide, 32, 32, {200, 0, 0, 255}, "alpha-pass depth occludes the overlapping farther triangle");
    pixelIs(pixels, kSide, 8, 55, probe ? Pixel{0, 0, 220, 255} : Pixel{0, 180, 0, 0},
            probe ? "alpha-fail fragments leave depth available" : "alpha-fail fragments still write color");
    pixelIs(pixels, kSide, 52, 55, {200, 0, 0, 255}, "a second alpha-passing triangle keeps its depth and color");

    uint64_t hash = 14695981039346656037ull;
    for (const uint8_t byte : pixels) hash = (hash ^ byte) * 1099511628211ull;
    std::printf("alpha/depth probe=%u: %u GL draws, %u six-triangle draws, RGBA hash %016llx\n",
                static_cast<unsigned>(probe), alphaDraws.load(), groupedAlphaDraws.load(), static_cast<unsigned long long>(hash));
    // An opaque mesh's depth writes overwrite earlier colour, so with batching
    // its seven triangles are one depth draw and one colour draw (as on
    // desktop) and no six-triangle range is left to group.
    const unsigned expectedWholeMesh = alphaBatchingEnabled() ? 2u : 0u;
    require(groupedAlphaDraws == 0u && wholeMeshAlphaDraws == expectedWholeMesh,
            "an opaque alpha-tested mesh takes one depth draw and one colour draw when batched");
}

void checkPairedAlphaDepth()
{
    using Blend = native_renderer::Blend;
    const Pixel red{200, 0, 0, 128}, green{0, 180, 0, 128}, blue{0, 0, 220, 128};
    const uint8_t alphaRamp[] = {128, 128, 128, 32, 128, 128, 128, 128};
    const std::array<Vertex, 15> triangles = {
        vertex(-0.8f, -0.8f, 4, red,   0.75f), vertex(1, -0.8f, 4, red,   0.75f), vertex(-0.8f, 1, 4, red,   0.75f),
        vertex(-0.6f, -0.6f, 3, green, 0.25f), vertex(1, -0.6f, 3, green, 0.75f), vertex(-0.6f, 1, 3, green, 0.25f),
        vertex(-0.5f, -0.5f, 2, blue,  0.75f), vertex(1, -0.5f, 3, blue,  0.25f), vertex(-0.5f, 1, 3, blue,  0.75f),
        vertex(-0.5f, -0.5f, 2, green, 0.25f), vertex(1, -0.5f, 3, green, 0.25f), vertex(-0.5f, 1, 3, green, 0.25f),
        vertex(-0.2f, -0.6f, 3, red,   0.75f), vertex(1, -0.6f, 3, red,   0.75f), vertex(-0.2f, 1, 3, red,   0.75f),
    };
    const Vertex depthProbe[] = {vertex(-1, -1, 2.5f, blue), vertex(3, -1, 2.5f, blue), vertex(-1, 3, 2.5f, blue)};
    DrawState state;
    state.texture = 2;
    state.clamp = 3;
    state.writeDepth = true;
    state.framebufferOnlyAlphaFail = true;
    state.alphaReference = 64;
    state.order = 2;
    DrawState probe;
    probe.blend = Blend::Opaque;
    probe.order = 3;
    const auto render = [&](bool grouped, bool addProbe, unsigned &draws) {
        native_renderer::beginFrame();
        native_renderer::uploadTexture(2, 2, 1, alphaRamp);
        if (grouped)
            emit(triangles.data(), triangles.size(), state);
        else
            for (size_t i = 0; i < triangles.size(); i += 3)
                emit(triangles.data() + i, 3, state); // control: pairing never crosses draw boundaries
        if (addProbe)
            emit(depthProbe, 3, probe);
        alphaDraws = 0;
        countAlphaDraws = true;
        finish(kSide);
        countAlphaDraws = false;
        draws = alphaDraws.load();
        return diagnosticFrame(kSide);
    };

    for (const auto blend : {Blend::Opaque, Blend::Normal, Blend::Additive, Blend::Subtract})
    {
        state.blend = blend;
        for (const bool probeDepth : {false, true})
        {
            unsigned pairedDraws, orderedDraws;
            const auto grouped = render(true, probeDepth, pairedDraws);
            const auto ordered = render(false, probeDepth, orderedDraws);
            require(grouped == ordered, "pairing preserves every RGBA byte across overlapping triangles and the depth probe");
            // Opaque depth writers overwrite earlier colour: batched, the
            // grouped mesh is one depth draw and one colour draw (as on desktop),
            // fewer than the separate triangles take.
            const bool overwrites = blend == Blend::Opaque && alphaBatchingEnabled();
            const unsigned expectedSavings = alphaPhasesPaired() ? triangles.size() / 3u - 1u : 0u;
            require(overwrites ? orderedDraws > pairedDraws
                               : pairedDraws + expectedSavings == orderedDraws,
                    "phase pairing combines GL ranges only when enabled");
            std::printf("phase pairing blend=%u probe=%u: %u versus %u GL draws, identical RGBA\n",
                        static_cast<unsigned>(blend), static_cast<unsigned>(probeDepth), pairedDraws, orderedDraws);
        }
    }
}

void checkMixedVertexAlphaDepth()
{
    const Pixel red{200, 0, 0, 128}, green{0, 180, 0, 32}, blue{0, 0, 220, 128};
    const Vertex triangles[] = {
        vertex(-0.9f, -0.7f, 2, red), vertex(-0.4f, -0.7f, 2, red), vertex(-0.9f, 0.7f, 2, red),
        vertex(-0.2f, -0.7f, 2, red), vertex( 0.3f, -0.7f, 2, red), vertex(-0.2f, 0.7f, 2, red),
        vertex( 0.4f, -0.7f, 2, green), vertex(0.9f, -0.7f, 2, green), vertex(0.4f, 0.7f, 2, green),
    };
    const Vertex background[] = {vertex(-1, -1, 3, blue), vertex(3, -1, 3, blue), vertex(-1, 3, 3, blue)};
    DrawState alphaTest;
    alphaTest.blend = native_renderer::Blend::Opaque;
    alphaTest.framebufferOnlyAlphaFail = true;
    alphaTest.alphaReference = 64;
    alphaTest.writeDepth = true;
    alphaTest.order = 2;
    DrawState probe;
    probe.blend = native_renderer::Blend::Opaque;
    probe.order = 3;

    const auto render = [&](bool grouped) {
        native_renderer::beginFrame();
        if (grouped)
            emit(triangles, std::size(triangles), alphaTest);
        else
            for (size_t first = 0; first < std::size(triangles); first += 3)
                emit(triangles + first, 3, alphaTest);
        emit(background, std::size(background), probe);
        finish(kSide);
        return diagnosticFrame(kSide);
    };

    const auto grouped = render(true);
    require(grouped == render(false), "a late vertex alpha change preserves the earlier triangles' depth classification");
    pixelIs(grouped, kSide, 6, 40, {200, 0, 0, 255}, "the first uniform triangle writes depth");
    pixelIs(grouped, kSide, 28, 40, {200, 0, 0, 255}, "the second uniform triangle writes depth");
    pixelIs(grouped, kSide, 48, 40, {0, 0, 220, 255}, "the final low-alpha triangle leaves depth available");
}

void checkKeptMeshes()
{
    // Kept meshes (on Android: ranges of shared vertex pages) draw their own
    // vertices; a replaced mesh's old range is reused only after the frames
    // that may still read it, and reusing it leaves the other meshes intact.
    DrawState state;
    state.blend = native_renderer::Blend::Opaque;
    state.order = 2;
    const Pixel green{0, 180, 0, 64}, blue{0, 0, 220, 64};
    const auto band = [](float bottom, float top, Pixel colour) {
        return std::array<Vertex, 6>{vertex(-1, bottom, 2, colour), vertex(1, bottom, 2, colour), vertex(1, top, 2, colour),
                                     vertex(-1, bottom, 2, colour), vertex(1, top, 2, colour), vertex(-1, top, 2, colour)};
    };
    constexpr uint64_t lowerId = 1u << 20, upperId = lowerId + 1, spareId = lowerId + 2, lateId = lowerId + 3;
    for (int frame = 0; frame < 8; ++frame)
    {
        native_renderer::beginFrame();
        if (frame == 0)
        {
            const auto l = band(-1, 0, lower), u = band(0, 1, upper);
            native_renderer::uploadMesh(lowerId, l.data(), 6);
            native_renderer::uploadMesh(upperId, u.data(), 6);
        }
        if (frame == 2)
        {
            const auto l = band(-1, 0, green), spare = band(-1, 1, blue);
            native_renderer::uploadMesh(lowerId, l.data(), 6);
            native_renderer::uploadMesh(spareId, spare.data(), 6);
        }
        if (frame == 6)
        {
            const auto late = band(-1, -0.5f, blue); // may take the lower band's first range now
            native_renderer::uploadMesh(lateId, late.data(), 6);
        }
        native_renderer::draw(lowerId, projection, state);
        native_renderer::draw(upperId, projection, state);
        if (frame >= 6)
            native_renderer::draw(lateId, projection, state);
        finish(kSide);
        const auto pixels = diagnosticFrame(kSide);
        pixelIs(pixels, kSide, 32, 0, {216, 48, 72, 126}, "a kept mesh keeps its vertices while others change");
        pixelIs(pixels, kSide, 32, 40, frame < 2 ? Pixel{32, 104, 192, 193} : Pixel{0, 180, 0, 128},
                "a replaced kept mesh draws its new vertices");
        if (frame >= 6)
            pixelIs(pixels, kSide, 32, kSide - 1, {0, 0, 220, 128}, "a reused range draws the new mesh");
    }
}

void checkEffectTargets()
{
    const auto rectangle = [](float left, float bottom, float right, float top, float depth, Pixel color, const DrawState &state) {
        const Vertex mesh[] = {
            vertex(left, bottom, depth, color), vertex(right, bottom, depth, color), vertex(right, top, depth, color),
            vertex(left, bottom, depth, color), vertex(right, top, depth, color), vertex(left, top, depth, color),
        };
        emit(mesh, std::size(mesh), state);
    };
    constexpr Pixel blue{0, 0, 160, 128}, red{200, 0, 0, 128}, green{0, 180, 0, 128};
    DrawState backdrop, receiver, shadow, glowing;
    backdrop.blend = receiver.blend = glowing.blend = native_renderer::Blend::Opaque;
    backdrop.background = true;
    backdrop.order = 1;
    receiver.order = 2;
    receiver.writeDepth = true;
    shadow.order = 7;
    shadow.shadowVolume = true;
    glowing.order = 8;

    const auto render = [&](uint32_t side, bool effects) {
        native_renderer::beginFrame();
        native_renderer::Fog fog;
        fog.enabled = effects;
        native_renderer::setFog(fog);
        native_renderer::GlowComposite glow;
        glow.enabled = effects;
        glow.rounds = 3;
        glow.amountA = 1.0f;
        native_renderer::setGlowComposite(glow);
        if (effects)
            rectangle(-1, -1, 1, 1, 0.5f, blue, backdrop);
        rectangle(0, -1, 1, 1, 2, red, receiver);
        if (effects)
        {
            rectangle(0.5f, -1, 1, 1, 1, red, shadow);
            rectangle(-1, 0, 1, 1, 3, green, glowing);
        }
        finish(side);
        const auto pixels = diagnosticFrame(side);
        pixelIs(pixels, side, side / 8, 3 * side / 4, effects ? Pixel{0, 0, 160, 255} : Pixel{0, 0, 0, 255},
                "background copy survives later use of the full-size scratch");
        pixelIs(pixels, side, side / 8, side / 4, effects ? Pixel{0, 180, 0, 255} : Pixel{0, 0, 0, 255},
                "glow clears its scratch and keeps scene depth available");
        pixelIs(pixels, side, 5 * side / 8, side / 4, {200, 0, 0, 255},
                "the receiver occludes the glow and regular geometry ignores backdrop depth");
        pixelIs(pixels, side, 7 * side / 8, side / 4, effects ? Pixel{100, 0, 0, 255} : Pixel{200, 0, 0, 255},
                "the mask borrows the scene stencil and remains visible after glow");
    };
    render(kSide, true);
    render(kSide, false);
    render(kSide + 16, true);
    render(kSide, true);
}
}

extern "C" void __real_glDrawArrays(GLenum mode, GLint first, GLsizei count);
extern "C" void __wrap_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (countAlphaDraws && mode == GL_TRIANGLES)
    {
        GLint program = 0, attachments = -1;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetProgramiv(static_cast<GLuint>(program), GL_ATTACHED_SHADERS, &attachments);
        require(attachments == 0, "the linked draw program has released its shader objects");
        ++alphaDraws;
        if (count == kDisjointVertices) ++groupedAlphaDraws;
        if (count == kWholeMeshVertices) ++wholeMeshAlphaDraws;
    }
    __real_glDrawArrays(mode, first, count);
}

int main(int argc, char **argv)
{
    const bool shared = argc == 1;
    require(shared || (argc == 2 && std::string_view(argv[1]) == "cpu"), "usage: shared_renderer_gles [cpu]");
    setenv("SOTC_ANDROID_FRAME_STATS", "1", 1);
    // These checks compare exact submission order; the phones' faster
    // normal-blend alpha path is an approximation measured on the device.
    setenv("SOTC_GL_ALPHA_FAST", "0", 0);
    EGLFixture egl(shared);
    native_renderer::updateTuning([](native_renderer::Tuning &tuning) {
        tuning.renderThread = true;
        tuning.asyncBuilds = false;
        tuning.warmShaders = false;
        tuning.msaa = 0;
        tuning.textureFilter = 1;
    });
    checkPresentation(shared);
    checkGsCapture(shared);
    checkAlphaDepth(false);
    checkAlphaDepth(true);
    checkPairedAlphaDepth();
    checkMixedVertexAlphaDepth();
    checkKeptMeshes();
    checkEffectTargets();
    std::printf("PASS: native Android GLES renderer, %s presentation and alpha/depth ordering\n", shared ? "shared" : "CPU");
}
