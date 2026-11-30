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
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace {
    unsigned checks = 0;
    void check(bool ok, const char *message) {
        ++checks;
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(nullptr); std::_Exit(1); }
    }
    void check(bool ok, const std::string &message) { check(ok, message.c_str()); }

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
int main(int argc, char **argv) {
    bool oldBloom = false, tryShared = false, failedShared = false;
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
        if (option == "expect-wait")
            expectSharedWait = true;
        else if (option == "expect-no-wait")
            expectSharedWait = false;
    }
    tryShared |= failedShared;
    const bool shared = tryShared && !failedShared;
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
    auto frame = [&](uint8_t r, uint8_t g, uint8_t b, bool held = false, uint32_t side = 64, bool readPixels = true) {
        using V = native_renderer::Vertex;
        V vertices[] = {{-1,-1,0,0,0,1,0,0,b,r,g,63}, {1,-1,0,0,0,1,1,0,b,r,g,63}, {1,1,0,0,0,1,1,1,r,g,b,63},
                        {-1,-1,0,0,0,1,0,0,b,r,g,63}, {1,1,0,0,0,1,1,1,r,g,b,63}, {-1,1,0,0,0,1,0,1,r,g,b,63}};
        native_renderer::beginFrame(); native_renderer::uploadMesh(1, vertices, 6);
        native_renderer::DrawState draw; draw.blend = native_renderer::Blend::Opaque; draw.order = 2;
        native_renderer::draw(1, clip, draw);
        native_renderer::Bloom bloom; bloom.enabled = true; bloom.temporal = 0.75f;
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
    const auto savedPixels = frame(180, 50, 20);
    std::string error; std::vector<uint8_t> saved, expectedHistory, actualHistory;
    check(native_renderer::captureState(saved, error), error);
    check(native_renderer::validateState(saved, error), error);
    native_renderer::detail::HistoryState decoded;
    check(native_renderer::detail::decodeHistoryState(saved, decoded, error), error);
    check(oldBloom ? decoded.bloom : decoded.gsBloom, "the exercised bloom history is active");
    check(decoded.previous.size() == savedPixels.size() && savedPixels.size() >= 4 && savedPixels[3] < 255,
          "the history fixture captures a scene with nonopaque alpha");
    for (size_t y = 0; y < decoded.height; ++y) {
        for (size_t x = 0; x < decoded.width; ++x) {
            const size_t history = (y * decoded.width + x) * 4;
            const size_t shown = ((decoded.height - y - 1) * decoded.width + x) * 4;
            check(std::equal(decoded.previous.data() + history, decoded.previous.data() + history + 3,
                             savedPixels.data() + shown) && decoded.previous[history + 3] == 255,
                  "previous-frame history preserves scene RGB and uses opaque alpha");
        }
    }
    const auto expected = frame(25, 200, 40);
    check(native_renderer::captureState(expectedHistory, error), error);
    frame(10, 20, 230); frame(10, 20, 200);
    check(native_renderer::captureState(actualHistory, error) && actualHistory != saved, "later timeline changes actual GPU history");
    auto broken = saved; broken.pop_back();
    check(!native_renderer::restoreState(broken, error), "malformed GPU history rejected before mutation");
    std::vector<uint8_t> intact;
    check(native_renderer::captureState(intact, error) && intact == actualHistory, "invalid GPU state leaves histories intact");
    check(native_renderer::resetStateFrame(error), error);
    decoded.previous[3] = 63;
    std::vector<uint8_t> customAlpha;
    ps2state::Writer writer(customAlpha, error, native_renderer::detail::HistoryStateLimit);
    check(native_renderer::detail::historyStateCodec(writer, decoded), error);
    check(native_renderer::restoreState(customAlpha, error), error);
    check(native_renderer::captureState(actualHistory, error) && actualHistory == customAlpha,
          "restored history retains its serialized alpha before a new frame");
    check(native_renderer::restoreState(saved, error), error);
    check(native_renderer::captureState(actualHistory, error) && actualHistory == saved, "RGBA8 GPU readback matches every restored temporal buffer");
    frame(25, 200, 40, true); // hidden partial guest frame; must not touch histories
    check(native_renderer::captureState(actualHistory, error) && actualHistory == saved, "discarded partial frame preserves restored history");
    const auto actual = frame(25, 200, 40);
    check(actual == expected, "same next whole frame renders identical RGBA8 after restore");
    check(native_renderer::captureState(actualHistory, error) && actualHistory == expectedHistory, "next-frame temporal state matches uninterrupted execution");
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

    constexpr uint64_t borrowedTexture = 100, ownedTexture = 101, truncatedTexture = 102, extraMipTexture = 103, texturedMesh = 100;
    const native_renderer::Vertex texturedQuad[] = {
        {-1,-1,0,0,0,1,0,1,128,128,128,128}, {1,-1,0,0,0,1,1,1,128,128,128,128}, {1,1,0,0,0,1,1,0,128,128,128,128},
        {-1,-1,0,0,0,1,0,1,128,128,128,128}, {1,1,0,0,0,1,1,0,128,128,128,128}, {-1,1,0,0,0,1,0,0,128,128,128,128}
    };
    native_renderer::uploadMesh(texturedMesh, texturedQuad, 6);
    const std::vector<uint8_t> mipChain{
        180,10,20,128, 100,40,80,64, 22,130,185,128, 91,2,130,128,
        31,211,73,128
    };
    {
        auto source = mipChain;
        native_renderer::uploadTexture(borrowedTexture, 2, 2, source.data(), 2);
    }
    tuning.asyncBuilds = true;
    auto textureProducer = std::make_shared<std::vector<uint8_t>>();
    const std::weak_ptr producer = textureProducer;
    check(native_renderer::buildAsync({ownedTexture}, [textureProducer, &mipChain] { *textureProducer = mipChain; }, [textureProducer] {
        const auto *inputAllocation = textureProducer->data();
        const bool exactCapacity = textureProducer->capacity() == textureProducer->size();
        native_renderer::uploadOwnedTexture(ownedTexture, 2, 2, std::move(*textureProducer), 2);
        check(!exactCapacity || textureProducer->data() != inputAllocation, "the upload queue takes ownership of the original allocation");
    }), "schedule the mip chain on the resource worker");
    textureProducer.reset();
    check(native_renderer::hasTexture(ownedTexture), "the pending build keeps its texture key");
    check(native_renderer::stateBarrier(error), error);
    check(producer.expired() && native_renderer::hasTexture(ownedTexture),
          "the producer is gone before rendering and the queued texture keeps its key");
    tuning.asyncBuilds = false;
    auto shortChain = mipChain;
    shortChain.pop_back();
    native_renderer::uploadOwnedTexture(truncatedTexture, 2, 2, std::move(shortChain), 2);
    check(!native_renderer::hasTexture(truncatedTexture), "an incomplete mip chain never enters the texture cache");
    native_renderer::uploadOwnedTexture(extraMipTexture, 1, 1, std::vector<uint8_t>(8, 128), 2);
    check(!native_renderer::hasTexture(extraMipTexture), "mip levels after 1x1 never enter the texture cache");

    const auto renderTexture = [&](uint64_t texture, float lod) {
        native_renderer::beginFrame();
        native_renderer::DrawState draw;
        draw.texture = texture;
        draw.blend = native_renderer::Blend::Opaque;
        draw.screen = true;
        draw.lodK = draw.maxLod = lod;
        native_renderer::draw(texturedMesh, clip, draw);
        return finishCinema(32);
    };
    check(renderTexture(ownedTexture, 0) == renderTexture(borrowedTexture, 0),
          "queued uploads retain identical base-level texels and alpha after the producers exit");
    const auto borrowedMip = renderTexture(borrowedTexture, 1);
    check(renderTexture(ownedTexture, 1) == borrowedMip && rowPixel(borrowedMip, 32, 16)[1] == 211,
          "the same cached mip chain supplies the explicitly selected last level");
    {
        std::vector<uint8_t> replacement{90, 10, 65, 128, 151, 80, 21, 128, 99, 64, 191, 128, 21, 81, 239, 128};
        native_renderer::uploadTexture(borrowedTexture, 3, 1, replacement.data(), 2);
        replacement.reserve(64);
        const auto *inputAllocation = replacement.data();
        native_renderer::uploadOwnedTexture(ownedTexture, 3, 1, std::move(replacement), 2);
        check(replacement.data() == inputAllocation, "spare vector capacity is kept out of the upload queue");
        std::fill(replacement.begin(), replacement.end(), 0);
    }
    check(renderTexture(ownedTexture, 0) == renderTexture(borrowedTexture, 0),
          "same-key replacement retains the pixels of a rectangular non-power-of-two base level");
    const auto borrowedReplacement = renderTexture(borrowedTexture, 1);
    check(renderTexture(ownedTexture, 1) == borrowedReplacement && rowPixel(borrowedReplacement, 32, 16)[2] == 239,
          "the shorter dimension stays at one pixel while the last mip is uploaded");

    if (shared) {
        Image savedFrame = LoadImageFromTexture(textureView(retained));
        const auto *bytes = static_cast<const uint8_t *>(savedFrame.data);
        check(bytes && std::equal(retainedPixels.begin(), retainedPixels.end(), bytes),
              "a leased texture retains all pixels across multiple publications and a resize");
        UnloadImage(savedFrame);
        native_renderer::releasePresentationFrame(retained.texture);
        native_renderer::releasePresentationFrame(current.texture);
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
