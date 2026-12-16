// Real GL-context regression: restore histories, then render the same next
// whole frame. Uses no game data and owns its detached renderer until exit.
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include "raylib.h"
#include "rlgl.h"
#include "runtime/desktop_video.h"
#include "runtime/host_menu.h"
#include "runtime/native_renderer.h"
#include "runtime/native_tuning.h"
#include "desktop_frame_pacing.h"
#include "native/native_history_state.h"
#include "native/native_pal_solar_flare.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>
#ifdef SOTC_TEST_HOST_FLUSH
#include <chrono>
#include <future>
#include <thread>
#endif

namespace {
    unsigned checks = 0;
    void check(bool ok, const char *message) {
        ++checks;
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(nullptr); std::_Exit(1); }
    }
    void check(bool ok, const std::string &message) { check(ok, message.c_str()); }
#ifdef SOTC_TEST_HOST_FLUSH
    std::thread::id hostThread;
    bool probeHostFlush = false;
    bool observedHostFlush = false;
#endif

    void checkPresentationFilters()
    {
        using desktop_video::FrameSource;
        using desktop_video::PresentedFrame;
        constexpr int width = 32, height = 16;
        Image source = GenImageColor(width, height, RED);
        const Texture2D texture = LoadTextureFromImage(source);
        UnloadImage(source);
        check(texture.id != 0, "presentation filter input texture");
        const auto upload = [&](Color color) {
            std::array<Color, width * height> pixels;
            pixels.fill(color);
            UpdateTexture(texture, pixels.data());
        };
        const auto present = [&](PresentedFrame frame, bool fsr, hostmenu::ScreenMode mode = hostmenu::kScreenFit) {
            BeginDrawing();
            ClearBackground(BLACK);
            desktop_video::draw(texture, width, height, false, mode, frame, fsr, true);
            rlDrawRenderBatchActive();
            Image shown = LoadImageFromScreen();
            check(shown.data, "read filtered window pixels");
            const Color center = GetImageColor(shown, shown.width / 2, shown.height / 2);
            UnloadImage(shown);
            EndDrawing();
            return center;
        };
        check(desktop_video::fxaaAvailable(), "initialize presentation FXAA");
        check(present({FrameSource::Native, 1}, false).r > 200, "filter the first native picture");
        // A held frame keeps its revision; a new upload can reuse a texture
        // name. Use different sentinels to tell reuse from rerendering.
        upload(GREEN);
        check(present({FrameSource::Native, 1}, false).r > 200, "reuse a held offscreen FXAA result");
        check(present({FrameSource::Native, 2}, false).g > 200, "a new revision reruns FXAA");
        upload(BLUE);
        check(present({FrameSource::Generated, 2}, false).b > 200, "a different frame source reruns FXAA");
        upload(RED);
        check(present({FrameSource::Generated, 2}, true).r > 200, "changing FSR reruns the built-in filters");
        upload(GREEN);
        check(present({FrameSource::Generated, 2}, true, hostmenu::kScreenWidescreen).g > 200,
              "a new viewport invalidates the previous FSR output");

        const auto shaderPath = std::filesystem::temp_directory_path() /
            ("sotc-presentation-time-" + std::to_string(native_renderer::nowUs()) + ".frag");
        {
            std::ofstream shader(shaderPath);
            shader << R"GLSL(#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;
uniform float time;
uniform int fsrSharpened;
out vec4 finalColor;
void main()
{
    vec2 rg = texture(texture0, fragTexCoord).rg;
    finalColor = vec4(rg, float(fsrSharpened) * 0.5 + fract(time) * 0.5, 1.0);
})GLSL";
            check(static_cast<bool>(shader), "write temporal shader fixture");
        }
        std::string error;
        const auto shaderName = shaderPath.string();
        const bool loaded = desktop_video::loadShader(shaderName.c_str(), error);
        std::filesystem::remove(shaderPath);
        check(loaded, error);
        const auto first = present({FrameSource::Native, 3}, true);
        upload(RED);
        WaitTime(0.05);
        const auto repeated = present({FrameSource::Native, 3}, true);
        check(first.g > 200 && repeated.g > 200 && first.b >= 127 && repeated.b >= 127 && first.b != repeated.b,
              "a held FSR picture keeps its filtered RGB while the imported shader time advances");
        UnloadTexture(texture);
        desktop_video::shutdown();
    }
}
#ifdef SOTC_TEST_HOST_FLUSH
extern "C" void __real_glFlush();
extern "C" void __wrap_glFlush()
{
    if (std::this_thread::get_id() == hostThread && probeHostFlush)
    {
        auto ready = std::async(std::launch::async, native_renderer::sharedFrameReady);
        check(ready.wait_for(std::chrono::seconds(1)) == std::future_status::ready && ready.get(),
              "another thread can access published frames during the presenter flush");
        observedHostFlush = true;
    }
    __real_glFlush();
}
#endif

int main(int argc, char **argv) {
#ifdef SOTC_TEST_HOST_FLUSH
    hostThread = std::this_thread::get_id();
#endif
    bool oldBloom = false, tryShared = false, failedShared = false, testCap30Buffer = false;
#if defined(_WIN32)
    bool expectSharedWait = false;
#else
    bool expectSharedWait = true;
#endif
    for (int i = 1; i < argc; ++i) {
        const std::string_view option(argv[i]);
        oldBloom |= option == "legacy-bloom";
        tryShared |= option == "shared";
        failedShared |= option == "failed-shared";
        testCap30Buffer |= option == "cap30-buffer";
        if (option == "expect-wait")
            expectSharedWait = true;
        else if (option == "expect-no-wait")
            expectSharedWait = false;
    }
    tryShared |= failedShared;
    const bool shared = tryShared && !failedShared;
    check(!testCap30Buffer || shared, "the cap30 buffer case requires shared OpenGL contexts");
#if defined(_WIN32)
    check(_putenv_s("SOTC_NATIVE_GL", "1") == 0, "set native OpenGL");
    check(_putenv_s("SOTC_BLOOM_OLD", oldBloom ? "1" : "") == 0, "set bloom path");
    check(_putenv_s("SOTC_PRESENT_CACHE", "1") == 0, "enable the presentation filter cache for this fixture");
#else
    setenv("SOTC_NATIVE_GL", "1", 1);
    if (oldBloom) setenv("SOTC_BLOOM_OLD", "1", 1); else unsetenv("SOTC_BLOOM_OLD");
#endif
    SetTraceLogLevel(LOG_WARNING); SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(160, 120, "SotC temporal history state fixture"); check(IsWindowReady(), "host GL context");
    auto *host = glfwGetCurrentContext();
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3); glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    auto *worker = glfwCreateWindow(16, 16, "history RenderThread", nullptr, tryShared ? host : nullptr); check(worker, "worker GL context");
    GLFWwindow *unshared = nullptr;
    std::function<void()> bindUnshared;
    unsigned sharedAttempts = 0, fallbackAttempts = 0;
    if (tryShared) {
        unshared = glfwCreateWindow(16, 16, "history RenderThread readback", nullptr, nullptr);
        check(unshared, "fallback GL context");
        bindUnshared = [unshared, &fallbackAttempts] {
            ++fallbackAttempts;
            glfwMakeContextCurrent(unshared);
        };
    }
    glfwMakeContextCurrent(host);
    native_renderer::setGlContext([&] {
        if (tryShared)
            ++sharedAttempts;
        if (!failedShared)
            glfwMakeContextCurrent(worker);
    }, tryShared, std::move(bindUnshared));
    native_renderer::tuning().renderThread = true; native_renderer::tuning().asyncBuilds = false;
    const float clip[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    unsigned frameNumber = 0;
    uint64_t presentationRevision = 0;
    uint64_t windowRevision = 0;
    native_renderer::PresentationFrame current{}, retained{};
    std::vector<uint8_t> retainedPixels;
    const auto textureView = [](const native_renderer::PresentationFrame &value) {
        return Texture2D{value.texture, static_cast<int>(value.width), static_cast<int>(value.height),
                         1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    };
    auto frame = [&](uint8_t r, uint8_t g, uint8_t b, bool held = false, uint32_t side = 64, bool readPixels = true,
                     float temporal = 0.75f) {
        using V = native_renderer::Vertex;
        V vertices[] = {{-1,-1,0,0,0,1,0,0,b,r,g,63}, {1,-1,0,0,0,1,1,0,b,r,g,63}, {1,1,0,0,0,1,1,1,r,g,b,63},
                        {-1,-1,0,0,0,1,0,0,b,r,g,63}, {1,1,0,0,0,1,1,1,r,g,b,63}, {-1,1,0,0,0,1,0,1,r,g,b,63}};
        native_renderer::beginFrame(); native_renderer::uploadMesh(1, vertices, 6);
        native_renderer::DrawState draw; draw.blend = native_renderer::Blend::Opaque; draw.order = 2;
        native_renderer::draw(1, clip, draw);
        native_renderer::Bloom bloom; bloom.enabled = true; bloom.temporal = temporal;
        bloom.threshold = 0.5f; bloom.zA = 1; bloom.zB = 0;
        bloom.maskColor[0] = r / 255.0f; bloom.maskColor[1] = g / 255.0f; bloom.maskColor[2] = b / 255.0f;
        bloom.color[0] = bloom.color[1] = bloom.color[2] = 0.25f; bloom.color[3] = 0.4f;
        native_renderer::setBloom(bloom);
        if (frameNumber++) {
            draw.previousFrame = true; draw.blend = native_renderer::Blend::Normal;
            draw.opacity = 0.2f; draw.order = 29;
            native_renderer::draw(1, clip, draw);
        }
        native_renderer::endFrame(side, side);
        std::string error; check(native_renderer::stateBarrier(error), error);
        std::vector<uint8_t> pixels; uint32_t w = 0, h = 0;
        using native_renderer::FrameRead;
        const auto expectedRead = held ? FrameRead::Unchanged : FrameRead::Updated;
        native_renderer::PresentationFrame windowFrame;
        check(native_renderer::readPresentationFrame(windowFrame, pixels, windowRevision, shared && held) == expectedRead &&
                  windowFrame.width == side && windowFrame.height == side, "finished window frame");
        check(native_renderer::sharedFrameReady() == shared && bool(windowFrame.texture) == shared,
              "window and renderer agree on the presentation path");
        if (shared) {
            check(pixels.empty(), "window latches the frame without receiving CPU pixels");
            if (held)
                check(windowFrame.texture == current.texture, "discarded partial frame retains the window texture");
            else {
                if (current.texture != retained.texture)
                    native_renderer::releasePresentationFrame(current.texture);
                current = windowFrame;
            }
        } else
            check(pixels.size() == (held ? 0u : side * side * 4u), "unshared window takes the CPU fallback");
        if (!readPixels)
            return pixels;
        check(native_renderer::readFrame(pixels, w, h, presentationRevision) == expectedRead && w == side && h == side,
              held ? "discarded partial frame keeps the previous picture" : "finished frame readback");
        std::vector<uint8_t> untouched;
        check(native_renderer::readFrame(untouched, w, h, presentationRevision) == FrameRead::Unchanged && untouched.empty(),
              "the presentation context can keep the last texture without copying the same frame again");
        return pixels;
    };
    retainedPixels = frame(220, 20, 10);
    {
        using native_renderer::FrameRead;
        using native_renderer::PresentationWait;
        native_renderer::PresentationFrame repeated;
        std::vector<uint8_t> pixels;
        check(native_renderer::readPresentationFrame(repeated, pixels, windowRevision, true) == FrameRead::Unchanged,
              "the latest frame repeats if the renderer has no new work");
        if (shared && expectSharedWait)
            check(repeated.wait == PresentationWait::TimedOut && repeated.waitUs > 0,
                  "shared presentation can wait for a fresh publication");
        else
            check(repeated.wait == PresentationWait::NotRequested && repeated.waitUs == 0,
                  "the window repeats the latest frame without waiting");
    }
    if (shared) {
        retained = current;
        auto target = LoadRenderTexture(retained.width, retained.height);
        check(target.id != 0, "window sampling target");
        BeginTextureMode(target);
        ClearBackground(BLACK);
        DrawTexture(textureView(retained), 0, 0, WHITE);
        EndTextureMode();
        Image sampled = LoadImageFromTexture(target.texture);
        check(sampled.data, "read window sampling target");
        const auto *actual = static_cast<const uint8_t *>(sampled.data);
        for (uint32_t y = 0; y < retained.height; ++y)
            for (uint32_t x = 0; x < retained.width; ++x) {
                const auto in = (y * retained.width + x) * 4u;
                const auto out = ((retained.height - 1u - y) * retained.width + x) * 4u;
                check(std::equal(actual + out, actual + out + 3u, retainedPixels.data() + in) && actual[out + 3u] == 255,
                      "the window samples the same RGB and orientation with opaque alpha");
            }
        check(retainedPixels[3] != 255 && retainedPixels[0] > retainedPixels[(retained.height - 1u) * retained.width * 4u],
              "the fixture reads the bright red top and nonopaque alpha first");
        UnloadImage(sampled);
        UnloadRenderTexture(target);
    }
    frame(180, 50, 20);
    std::string error; std::vector<uint8_t> saved, expectedHistory, actualHistory;
    check(native_renderer::captureState(saved, error), error);
    check(native_renderer::validateState(saved, error), error);
    native_renderer::detail::HistoryState decoded;
    check(native_renderer::detail::decodeHistoryState(saved, decoded, error), error);
    check(oldBloom ? decoded.bloom : decoded.gsBloom, "the exercised bloom history is active");
    check(!decoded.previous.empty(), "previous-frame feedback is captured");
    const auto expected = frame(25, 200, 40);
    check(native_renderer::captureState(expectedHistory, error), error);
    frame(10, 20, 230); frame(10, 20, 200);
    check(native_renderer::captureState(actualHistory, error) && actualHistory != saved, "later timeline changes actual GPU history");
    auto broken = saved; broken.pop_back();
    check(!native_renderer::restoreState(broken, error), "malformed GPU history rejected before mutation");
    std::vector<uint8_t> intact;
    check(native_renderer::captureState(intact, error) && intact == actualHistory, "invalid GPU state leaves histories intact");
    check(native_renderer::resetStateFrame(error), error);
    check(native_renderer::restoreState(saved, error), error);
    check(native_renderer::captureState(actualHistory, error) && actualHistory == saved, "RGBA8 GPU readback matches every restored temporal buffer");
    frame(25, 200, 40, true); // hidden partial guest frame; must not touch histories
    check(native_renderer::captureState(actualHistory, error) && actualHistory == saved, "discarded partial frame preserves restored history");
    const auto actual = frame(25, 200, 40);
    check(actual == expected, "same next whole frame renders identical RGBA8 after restore");
    check(native_renderer::captureState(actualHistory, error) && actualHistory == expectedHistory, "next-frame temporal state matches uninterrupted execution");
    if (!oldBloom) {
        check(native_renderer::restoreState(saved, error), error);
        frame(25, 200, 40, false, 64, true, 0.0f);
        native_renderer::detail::HistoryState bypassed;
        check(native_renderer::captureState(actualHistory, error) &&
                  native_renderer::detail::decodeHistoryState(actualHistory, bypassed, error) &&
                  bypassed.gsBloom && bypassed.gsBloomPixels == decoded.gsBloomPixels,
              "zero temporal alpha preserves the last GS bloom history");
        frame(25, 200, 40);
        check(native_renderer::captureState(actualHistory, error) &&
                  native_renderer::detail::decodeHistoryState(actualHistory, bypassed, error) &&
                  native_renderer::detail::decodeHistoryState(expectedHistory, decoded, error) &&
                  bypassed.gsBloomPixels == decoded.gsBloomPixels,
              "positive temporal alpha resumes the preserved GS bloom history");
    }
    frame(10, 20, 230, false, 96, false);
    check(native_renderer::resetStateFrame(error), error);
    check(native_renderer::restoreState(saved, error), error);
    check(native_renderer::captureState(actualHistory, error) && actualHistory == saved, "restoring at a different target size rebuilds the saved history");
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> heldPixels;
    check(native_renderer::latestFrame(heldPixels, w, h) && w == 96 && h == 96,
          "a diagnostic read sees the displayed frame after restoring a smaller state");
    frame(0, 0, 0, true, 96, false); // finish the partial frame created by the state restore

    const auto drawScreen = [&](float bottom, float top, uint8_t r, uint8_t g, uint32_t order,
                                bool feedback = false, bool screenCopy = false) {
        using V = native_renderer::Vertex;
        const V vertices[] = {
            {-1,bottom,0,0,0,1,0,1,r,g,0,128}, {1,bottom,0,0,0,1,1,1,r,g,0,128},
            {1,top,0,0,0,1,1,0,r,g,0,128}, {-1,bottom,0,0,0,1,0,1,r,g,0,128},
            {1,top,0,0,0,1,1,0,r,g,0,128}, {-1,top,0,0,0,1,0,0,r,g,0,128}
        };
        const uint64_t mesh = ++frameNumber;
        native_renderer::uploadMesh(mesh, vertices, 6);
        native_renderer::DrawState draw;
        draw.screen = true;
        draw.order = order;
        draw.previousFrame = feedback;
        draw.screenCopy = screenCopy;
        draw.blend = native_renderer::Blend::Opaque;
        native_renderer::draw(mesh, clip, draw);
    };
    const auto drawBars = [&] {
        drawScreen(0.75f, 1.0f, 0, 0, 28);
        drawScreen(-1.0f, -0.75f, 0, 0, 28);
    };
    const auto finishCinema = [&](uint32_t size) {
        native_renderer::endFrame(size, size);
        check(native_renderer::stateBarrier(error), error);
        std::vector<uint8_t> rgba;
        uint32_t width = 0, height = 0;
        check(native_renderer::latestFrame(rgba, width, height) && width == size && height == size &&
              rgba.size() == size_t(size) * size * 4u, "read back the complete cinematic frame");
        return rgba;
    };
    const auto rowPixel = [](const std::vector<uint8_t> &rgba, uint32_t size, uint32_t y) {
        return rgba.data() + (y * size + size / 2) * 4;
    };
    constexpr uint32_t cinemaSize = 112;
    native_renderer::beginFrame();
    drawScreen(-1, 1, 255, 0, 2);
    drawBars();
    finishCinema(96);

    native_renderer::beginFrame();
    drawScreen(-1, 1, 0, 255, 2);
    drawScreen(-1, 1, 128, 128, 29, true);
    const auto resized = finishCinema(cinemaSize);
    check(rowPixel(resized, cinemaSize, 1)[1] == 255 && rowPixel(resized, cinemaSize, cinemaSize / 2)[1] == 255,
          "a resized cinematic frame ignores missing history, including the old bars");

    native_renderer::beginFrame();
    drawScreen(-1, 1, 255, 0, 2);
    drawScreen(-1, 1, 128, 128, 27, true);
    drawBars();
    const auto feedback = finishCinema(cinemaSize);
    const auto black = [&](const std::vector<uint8_t> &rgba, uint32_t row) {
        const auto *pixel = rowPixel(rgba, cinemaSize, row);
        return pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0;
    };
    check(rowPixel(feedback, cinemaSize, cinemaSize / 2)[1] == 255 &&
          black(feedback, 1) && black(feedback, cinemaSize - 2),
          "valid feedback affects the scene while the current letterbox stays black");

    auto &tuning = native_renderer::tuning();
    tuning.hazeSource = 2; // previous-frame source requested on a fresh framebuffer
    native_renderer::beginFrame();
    drawScreen(-1, 1, 0, 255, 2);
    drawScreen(-1, 1, 128, 128, 19, false, true);
    const auto copy = finishCinema(80);
    check(rowPixel(copy, 80, 40)[1] == 255,
          "a screen copy uses the current scene until its requested history exists");
    tuning.hazeSource = 0;

    const auto compositeThenBlur = [&](bool redraw) {
        tuning.midFrameRedraw = redraw ? 1.0f : 0.0f;
        native_renderer::beginFrame();
        drawScreen(-1, 1, 0, 255, 2);
        drawScreen(-1, 1, 255, 0, 8);
        native_renderer::GlowComposite glow;
        glow.enabled = true;
        glow.amountA = 0.5f;
        native_renderer::setGlowComposite(glow);
        native_renderer::ScreenBlur blur;
        blur.order = 23;
        blur.steps = 1;
        native_renderer::addScreenBlur(blur);
        drawBars();
        return finishCinema(cinemaSize);
    };
    const auto composite = compositeThenBlur(false);
    const auto *center = rowPixel(composite, cinemaSize, cinemaSize / 2);
    check(center[0] >= 127 && center[0] <= 128 && center[1] >= 127 && center[1] <= 128 &&
          black(composite, 1) && black(composite, cinemaSize - 2),
          "cinematic blur retains the earlier glow blend and the later letterbox");
    check(compositeThenBlur(true) == composite,
          "redraw uses the composited source when a screen effect precedes blur");

    using S = native_renderer::detail::PalSolarFlare;
    S solar;
    solar.enabled = true;
    solar.resetHistory = true;
    solar.drawWidth = 64;
    solar.drawHeight = 48;
    solar.z = 500;
    solar.zB = 1000.0f;
    solar.spriteMask = S::requiredSprites;
    for (uint32_t i = 0; i < S::fanCount; ++i)
    {
        auto *fan = solar.vertices.data() + i * S::fanVertices;
        fan[0] = {32.0f, 18.0f, i == 0 ? 0x802060FFu : 0x082060FFu};
        for (uint32_t n = 1; n < S::fanVertices; ++n)
        {
            const float a = float(n - 1) * (6.283185307f / 32.0f);
            fan[n] = {32.0f + std::cos(a) * 22.0f, 18.0f + std::sin(a) * 20.0f, 0};
        }
    }
    solar.vertexCount = static_cast<uint32_t>(solar.vertices.size());
    const auto solarSprite = [&](uint32_t index, float dstW, float dstH, float srcW, float srcH) {
        solar.sprites[index] = {{-0.5f - dstW / 2, -0.5f - dstH / 2, dstW, dstH},
                                {0.0f, 0.0f, srcW, srcH}, {1, 1, 1, 1}};
    };
    solarSprite(S::Reduce256, 256, 256, 64, 48);
    solarSprite(S::Reduce128, 128, 128, 256, 256);
    solarSprite(S::Reduce64, 64, 64, 128, 128);
    solarSprite(S::ApplyHistory, 64, 64, 64, 64);
    solarSprite(S::BlurBase, 64, 64, 64, 64);
    for (uint32_t i = S::BlurFirst; i <= S::BlurLast; ++i)
        solarSprite(i, 64, 64, 64, 64);
    for (uint32_t i = S::ZoomFirst; i <= S::ZoomLast; ++i)
        solarSprite(i, 64, 64, 64, 64);
    solarSprite(S::Enlarge128, 128, 128, 64, 64);
    solarSprite(S::Enlarge256, 256, 256, 128, 128);
    solarSprite(S::Composite, 64, 48, 256, 256);

    tuning.midFrameRedraw = 0;
    const auto renderSolar = [&](float wallLeft, const S *effect) {
        native_renderer::beginFrame();
        native_renderer::setBloom({});
        native_renderer::setGlowComposite({});
        using V = native_renderer::Vertex;
        const V wall[] = {
            {wallLeft,-1,0,0,0,1,0,0,0,0,0,128}, {1,-1,0,0,0,1,0,0,0,0,0,128},
            {1,1,0,0,0,1,0,0,0,0,0,128}, {wallLeft,-1,0,0,0,1,0,0,0,0,0,128},
            {1,1,0,0,0,1,0,0,0,0,0,128}, {wallLeft,1,0,0,0,1,0,0,0,0,0,128}
        };
        const uint64_t mesh = ++frameNumber;
        native_renderer::uploadMesh(mesh, wall, 6);
        native_renderer::DrawState state;
        state.order = 2;
        native_renderer::draw(mesh, clip, state);
        drawScreen(0.7f, 1.0f, 0, 0, 28);
        if (effect)
            native_renderer::detail::stagePalSolarFlare(effect);
        return finishCinema(64);
    };
    const auto redAt = [](const auto &rgba, uint32_t x, uint32_t y) { return rgba[(y * 64 + x) * 4]; };
    const auto clearSolar = renderSolar(1.0f, &solar);
    check(redAt(clearSolar, 23, 23) > 30 && redAt(clearSolar, 41, 23) > 30 && redAt(clearSolar, 23, 53) == 0 &&
          redAt(clearSolar, 32, 4) == 0, "PAL flare follows guest draw-height coordinates and stays behind later overlays");
    const auto partialSolar = renderSolar(0.0f, &solar);
    check(redAt(partialSolar, 23, 23) == redAt(clearSolar, 23, 23) && redAt(partialSolar, 41, 23) == 0,
          "PAL flare uses world depth per pixel before reducing the fan mask");
    solar.resetHistory = false;
    solar.spriteMask |= S::blurSprites;
    const auto historySolar = renderSolar(-1.0f, &solar);
    check(redAt(historySolar, 23, 23) > 30 && redAt(historySolar, 41, 23) == 0,
          "PAL solar feedback carries the earlier visible mask through the guest history pass");
    const auto absentSolar = renderSolar(-1.0f, nullptr);
    check(redAt(absentSolar, 23, 23) == 0, "a frame with no PAL flare packet draws no stale flare");

    constexpr uint32_t shadowWidth = 1152, shadowHeight = 1008, shadowX = 508;
    const float shadowLeft = -1.0f + 2.0f * shadowX / shadowWidth;
    const float shadowRight = shadowLeft + 2.0f / shadowWidth;
    // A single stencil column between the old mask samples at 2.25x.
    using V = native_renderer::Vertex;
    const V shadow[] = {
        {shadowLeft,-1,1,0,0,1,0,0,0,0,0,128}, {shadowRight,-1,1,0,0,1,0,0,0,0,0,128},
        {shadowLeft,1,1,0,0,1,0,0,0,0,0,128}, {shadowLeft,1,1,0,0,1,0,0,0,0,0,128},
        {shadowRight,-1,1,0,0,1,0,0,0,0,0,128}, {shadowRight,1,1,0,0,1,0,0,0,0,0,128}
    };
    native_renderer::beginFrame();
    drawScreen(-1, 1, 255, 255, 2);
    const uint64_t shadowMesh = ++frameNumber;
    native_renderer::uploadMesh(shadowMesh, shadow, 6);
    native_renderer::DrawState shadowState;
    shadowState.order = 7;
    shadowState.shadowVolume = true;
    shadowState.shadow = 1.0f;
    native_renderer::draw(shadowMesh, clip, shadowState);
    native_renderer::endFrame(shadowWidth, shadowHeight);
    check(native_renderer::stateBarrier(error), error);
    std::vector<uint8_t> shadowImage;
    uint32_t actualWidth = 0, actualHeight = 0;
    check(native_renderer::latestFrame(shadowImage, actualWidth, actualHeight) &&
          actualWidth == shadowWidth && actualHeight == shadowHeight &&
          shadowImage.size() == size_t(shadowWidth) * shadowHeight * 4u, "read back the shadow mask fixture");
    const auto shadowRed = [&](uint32_t x) { return shadowImage[(shadowHeight / 2u * shadowWidth + x) * 4u]; };
    check(shadowRed(shadowX - 16u) == 255 && shadowRed(shadowX + 16u) == 255,
          "soft shadow leaves pixels outside the mask clear");
    check(shadowRed(shadowX) < 250 && shadowRed(shadowX) > 180,
          "the reduced mask keeps thin shadow coverage at a fractional render scale");

    if (shared) {
        Image savedFrame = LoadImageFromTexture(textureView(retained));
        const auto *bytes = static_cast<const uint8_t *>(savedFrame.data);
        check(bytes && std::equal(retainedPixels.begin(), retainedPixels.end(), bytes),
              "a leased texture retains all pixels across multiple publications and a resize");
        UnloadImage(savedFrame);
#ifdef SOTC_TEST_HOST_FLUSH
        probeHostFlush = true;
#endif
        native_renderer::releasePresentationFrame(retained.texture);
#ifdef SOTC_TEST_HOST_FLUSH
        probeHostFlush = false;
        check(observedHostFlush, "exercise the presenter's sampling fence flush");
#endif
        native_renderer::releasePresentationFrame(current.texture);
    }
    if (testCap30Buffer) {
        using native_renderer::FrameRead;
        native_renderer::tuning().renderThread = false;
        const auto publish = [] {
            native_renderer::beginFrame();
            native_renderer::endFrame(64, 64);
        };
        unsigned texture = 0;
        uint64_t revision = 0;
        const auto poll = [&](bool waitForFreshFrame) {
            native_renderer::PresentationFrame picture;
            std::vector<uint8_t> pixels;
            const auto result = native_renderer::readPresentationFrame(picture, pixels, revision, waitForFreshFrame);
            check(picture.texture && pixels.empty(), "the burst case uses shared textures");
            if (result == FrameRead::Updated) {
                native_renderer::releasePresentationFrame(texture);
                texture = picture.texture;
            }
            return result;
        };
        publish();
        check(poll(false) == FrameRead::Updated, "latch the frame before the first burst");
        for (bool capped : {false, true}) {
            native_renderer::tuning().frameCap30 = capped;
            uint64_t burstUs = 0;
            // The history frame must be younger than 25 ms. Retry if the test
            // process was descheduled while preparing the two publications.
            for (int attempt = 0; attempt < 4; ++attempt) {
                const auto start = native_renderer::nowUs();
                publish();
                publish();
                burstUs = native_renderer::nowUs() - start;
                if (burstUs < 20000u)
                    break;
                check(poll(false) == FrameRead::Updated, "refresh the baseline after a slow fixture burst");
            }
            check(burstUs < 20000u, "publish both frames inside the buffer's freshness window");
            const uint64_t beforeBurst = revision;
            check(poll(true) == FrameRead::Updated && revision == beforeBurst + (capped ? 1u : 2u),
                  "the cap selects the recent predecessor, while uncapped selects the latest frame");
            check(poll(true) == (capped ? FrameRead::Updated : FrameRead::Unchanged) && revision == beforeBurst + 2u,
                  "without another publication, the cap uses the remaining fresh frame on the next poll");
        }
        native_renderer::releasePresentationFrame(texture);
    }
    check(sharedAttempts == unsigned(tryShared), "attempt the shared worker once when requested");
    check(fallbackAttempts == unsigned(failedShared), "retry with the unshared worker only after a shared bind failure");
    native_renderer::shutdownGl();
    glfwDestroyWindow(worker);
    if (unshared) glfwDestroyWindow(unshared);
    checkPresentationFilters();
    CloseWindow();
    std::printf("PASS: %u native GPU state checks, %s bloom, %s presentation\n",
                checks, oldBloom ? "legacy" : "GS", shared ? "shared" : failedShared ? "CPU fallback" : "CPU");
}
