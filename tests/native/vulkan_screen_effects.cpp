// ROM-free pixel checks for framebuffer-reading effects on the Vulkan backend.
#include "vulkan/vk_backend.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace
{
    using namespace native_renderer;
    using detail::Backend;
    using Rgb = std::array<uint8_t, 3>;

    constexpr uint32_t width = 65, height = 63;
    constexpr float clip[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    constexpr Rgb red{255, 0, 0}, green{0, 255, 0}, blue{0, 0, 255}, neutral{128, 128, 128};
    enum Mesh : uint64_t { Red = 1, Green, BlueRight, Neutral, RedTop, BlueBottom, NeutralFlipped, BlueQuarter, GreenRight };

    void require(bool ok, const char *message, const std::string &error = {})
    {
        if (ok)
            return;
        std::fprintf(stderr, "FAIL: %s\n%s\n", message, error.c_str());
        std::exit(1);
    }

    void upload(Backend &backend, Mesh mesh, Rgb rgb, float left = -1, float bottom = -1, float top = 1, bool flip = false)
    {
        const auto vertex = [rgb, flip](float x, float y, float u, float v) {
            return Vertex{x, y, 0, 0, 0, 1, flip ? 1.0f - u : u, flip ? 1.0f - v : v, rgb[0], rgb[1], rgb[2], 128};
        };
        const std::array vertices{
            vertex(left, bottom, 0, 1), vertex(1, bottom, 1, 1), vertex(1, top, 1, 0),
            vertex(left, bottom, 0, 1), vertex(1, top, 1, 0), vertex(left, top, 0, 0)
        };
        backend.uploadMesh(mesh, vertices.data(), static_cast<uint32_t>(vertices.size()), false);
    }

    void draw(Backend &backend, Mesh mesh, uint32_t order, DrawState state = {})
    {
        state.order = order;
        state.blend = Blend::Opaque;
        state.screen = true;
        state.clamp = 3;
        backend.draw(mesh, clip, state);
    }

    struct Output
    {
        FrameRead read(Backend &backend)
        {
            return backend.readFrame(rgba, w, h, &revision);
        }

        void finish(Backend &backend, uint32_t expectedWidth = width, uint32_t expectedHeight = height)
        {
            backend.endFrame(expectedWidth, expectedHeight);
            require(read(backend) == FrameRead::Updated && w == expectedWidth && h == expectedHeight &&
                    rgba.size() == size_t(w) * h * 4u, "published a complete RGBA8 frame");
        }

        void expect(uint32_t x, uint32_t y, Rgb rgb, const char *message) const
        {
            const auto *pixel = rgba.data() + 4u * (y * w + x);
            for (size_t i = 0; i < rgb.size(); ++i)
            {
                if (std::abs(static_cast<int>(pixel[i]) - rgb[i]) > 1)
                {
                    std::fprintf(stderr, "Pixel (%u, %u) was %u,%u,%u, expected %u,%u,%u\n", x, y,
                                 unsigned(pixel[0]), unsigned(pixel[1]), unsigned(pixel[2]),
                                 unsigned(rgb[0]), unsigned(rgb[1]), unsigned(rgb[2]));
                    require(false, message);
                }
            }
        }

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        uint64_t revision = 0;
    };
}

int main()
{
    std::string error;
#if !defined(__ANDROID__)
    bool hasStencil = false;
#endif
    {
        vulkan::Context probe;
        if (!probe.initialize({}, error))
        {
            std::fprintf(stderr, "SKIP: Vulkan device unavailable (%s)\n", error.c_str());
            return 77;
        }
#if !defined(__ANDROID__)
        constexpr auto features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        hasStencil = probe.supportsFormat(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_IMAGE_TILING_OPTIMAL, features) ||
                     probe.supportsFormat(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_TILING_OPTIMAL, features);
#endif
    }
#if !defined(__ANDROID__)
    const bool hardShadows = std::getenv("SOTC_SHADOW_HARD") != nullptr;
    if (hardShadows && !hasStencil)
    {
        std::fputs("SKIP: no sampleable Vulkan depth/stencil format\n", stderr);
        return 77;
    }
#endif
    std::unique_ptr<Backend> backend(detail::createVulkanBackend(error));
    require(bool(backend), "create Vulkan renderer", error);
    const auto uploadMeshes = [&] {
        upload(*backend, Red, red);
        upload(*backend, Green, green);
        upload(*backend, BlueRight, blue, 0);
        upload(*backend, Neutral, neutral);
        upload(*backend, RedTop, red, -1, 0);
        upload(*backend, BlueBottom, blue, -1, -1, 0);
        upload(*backend, NeutralFlipped, neutral, -1, -1, 1, true);
        upload(*backend, BlueQuarter, blue, 0.5f);
        upload(*backend, GreenRight, green, 0.5f);
    };
    uploadMeshes();
    DrawState haze;
    haze.screenCopy = true;
    Output output;
#if !defined(__ANDROID__)
    if (hasStencil)
    {
        // Identical projected triangles at three depths. The reverse winding
        // cap behind the receiver fails the depth test, while a near cap cancels it.
        constexpr uint64_t flippedShadow = 100;
        const std::array<Vertex, 6> reverseWinding{{
            {0.5f, -1, 0}, {1, 1, 0}, {1, -1, 0},
            {0.5f, -1, 0}, {0.5f, 1, 0}, {1, 1, 0},
        }};
        backend->uploadMesh(flippedShadow, reverseWinding.data(), static_cast<uint32_t>(reverseWinding.size()), false);
        constexpr float nearClip[] = {0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5f};
        constexpr float farClip[] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2};
        DrawState receiver;
        receiver.blend = Blend::Opaque;
        receiver.order = 2;
        DrawState volume;
        volume.order = 7;
        volume.shadowVolume = true;
        volume.shadow = 0.5f;

        backend->beginFrame();
        backend->draw(Red, clip, receiver);
        backend->draw(GreenRight, nearClip, volume);
        backend->draw(flippedShadow, farClip, volume);
        output.finish(*backend);
        output.expect(16, 32, red, "shadow volumes leave uncounted pixels intact");
        output.expect(59, 32, {128, 0, 0}, "passing volume cap darkens the receiver");
        const auto edge = output.rgba[4u * (32u * width + 48u)];
        if (hardShadows)
            require(edge == 255, "hard shadow leaves pixels immediately outside the volume intact");
        else
            require(edge > 128 && edge < 255, "soft shadow filters the volume edge");

        backend->beginFrame();
        backend->draw(Red, clip, receiver);
        backend->draw(GreenRight, nearClip, volume);
        backend->draw(flippedShadow, nearClip, volume);
        output.finish(*backend);
        output.expect(59, 32, red, "opposite passing faces cancel and stencil clears every frame");

        backend->beginFrame();
        backend->draw(Red, clip, receiver);
        backend->draw(GreenRight, nearClip, volume);
        receiver.order = 8;
        backend->draw(GreenRight, clip, receiver);
        output.finish(*backend);
        output.expect(59, 32, green, "later depth-tested geometry covers the completed shadow");

        if (!hardShadows)
        {
            receiver.order = 2;
            constexpr uint32_t shadowWidth = 1152, shadowHeight = 1008, shadowX = 508;
            // Project a single stencil column between the old mask samples at 2.25x.
            constexpr float thinClip[] = {0.5f / shadowWidth, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0,
                                          (shadowX + 0.5f) / shadowWidth - 0.5f, 0, 0, 0.5f};
            backend->beginFrame();
            backend->draw(Red, clip, receiver);
            backend->draw(Green, thinClip, volume);
            output.finish(*backend, shadowWidth, shadowHeight);
            output.expect(shadowX - 16u, shadowHeight / 2u, red, "soft shadow leaves pixels outside the mask clear");
            const auto centre = output.rgba[4u * (shadowHeight / 2u * shadowWidth + shadowX)];
            require(centre < 253 && centre > 210, "the reduced mask keeps thin shadow coverage at a fractional render scale");

            // Each resize replaces the shadow views. Use only soft shadows so
            // another effect cannot hide a missing fullscreen pool reset.
            for (uint32_t i = 1; i <= 16; ++i)
            {
                const uint32_t resizedWidth = width + i, resizedHeight = height + i % 5;
                backend->beginFrame();
                backend->draw(Red, clip, receiver);
                backend->draw(GreenRight, nearClip, volume);
                backend->draw(flippedShadow, farClip, volume);
                output.finish(*backend, resizedWidth, resizedHeight);
                output.expect(16, resizedHeight / 2, red, "resized shadow preserves uncounted pixels");
                output.expect(resizedWidth - 3, resizedHeight / 2, {128, 0, 0}, "resized shadow uses the new mask");
            }
        }

        std::puts(hardShadows ? "PASS: Vulkan hard stencil shadows" : "PASS: Vulkan soft stencil shadows");
    }
#endif
    for (bool reverse : {false, true})
    {
        backend->beginFrame();
        draw(*backend, Red, 2);
        draw(*backend, Neutral, 19, haze);
        draw(*backend, Neutral, 23, haze);
        output.finish(*backend);
        output.expect(16, 24, red, "earlier screen source initially contains red");

        backend->beginFrame();
        draw(*backend, Green, 2);
        draw(*backend, BlueRight, 21);
        draw(*backend, Neutral, reverse ? 23 : 19, haze);
        draw(*backend, Neutral, reverse ? 19 : 23, haze);
        output.finish(*backend);
        output.expect(16, 24, green, "first copy reads this frame's world before its draw");
        output.expect(48, 24, blue, "second copy reads the intervening opaque layer");
    }

    backend->beginFrame();
    draw(*backend, Green, 2);
    draw(*backend, BlueRight, 8);
    draw(*backend, Red, 10);
    draw(*backend, Neutral, 11, haze);
    DrawState water;
    water.refractionSample = true;
    draw(*backend, NeutralFlipped, 12, water);
    output.finish(*backend);
    output.expect(16, 15, green, "water reads the layer-9 prefix despite a later haze capture");
    output.expect(48, 15, blue, "water samples its projected screen coordinate");

    backend->beginFrame();
    DrawState mirrorSource;
    mirrorSource.reflectionSource = true;
    draw(*backend, RedTop, 17, mirrorSource);
    draw(*backend, BlueBottom, 17, mirrorSource);
    draw(*backend, Green, 2);
    output.finish(*backend);
    output.expect(16, 15, green, "reflection source stays outside the main render");

    backend->beginFrame();
    draw(*backend, BlueBottom, 17, mirrorSource);
    draw(*backend, RedTop, 17, mirrorSource);
    draw(*backend, Green, 2);
    DrawState mirror;
    mirror.reflectionSample = true;
    draw(*backend, NeutralFlipped, 20, mirror);
    output.finish(*backend);
    output.expect(16, 15, red, "reflection overlay reads the top of the mirrored scene");
    output.expect(48, 47, blue, "reflection overlay reads the bottom of the mirrored scene");

    std::vector<uint8_t> saved, afterHold;
    require(backend->captureState(saved, error), "save completed reflection frame", error);
    backend->beginFrame();
    draw(*backend, Red, 2);
    backend->holdFrame();
    backend->endFrame(width + 1, height + 1);
    require(output.read(*backend) == FrameRead::Unchanged, "held frame keeps the published revision");
    require(backend->captureState(afterHold, error) && afterHold == saved, "held frame keeps the saved feedback pixels", error);

    backend->beginFrame();
    draw(*backend, Green, 2);
    output.finish(*backend);
    require(backend->validateState(saved, error) && backend->restoreState(saved, error) && backend->resetStateFrame(),
            "restore temporal history and reset frame recording", error);
    backend->beginFrame();
    uploadMeshes();
    draw(*backend, Green, 2);
    backend->endFrame(width, height);
    require(output.read(*backend) == FrameRead::Unchanged, "state reset suppresses the incomplete frame");

    backend->beginFrame();
    DrawState previous;
    previous.previousFrame = true;
    draw(*backend, Neutral, 30, previous);
    output.finish(*backend);
    output.expect(16, 15, red, "restored previous-frame draw samples top row through UVs");
    output.expect(48, 47, blue, "restored previous-frame draw samples bottom row through UVs");
    ScreenBlur blur;
    blur.order = 12;
    blur.dx = 128.0f; // One quarter of the 512-pixel PS2 frame.
    blur.steps = 2;
    backend->beginFrame();
    draw(*backend, GreenRight, blur.order); // Submitted first, drawn after the effect.
    draw(*backend, Red, 2);
    draw(*backend, BlueRight, 3);
    backend->addScreenBlur(blur);
    output.finish(*backend);
    output.expect(8, 32, red, "the translated quad leaves the unclipped left edge intact");
    output.expect(38, 32, red, "both taps sample the same immutable red prefix");
    output.expect(45, 32, {128, 0, 128}, "two translated copies average the prefix colors");
    output.expect(55, 32, green, "draws at the blur layer cover the completed effect");

    ScreenBlur vertical;
    vertical.order = blur.order;
    vertical.dy = 112.0f;
    vertical.steps = 1;
    backend->beginFrame();
    draw(*backend, RedTop, 2);
    draw(*backend, BlueBottom, 3);
    backend->addScreenBlur(vertical);
    output.finish(*backend);
    output.expect(32, 40, red, "positive PS2 screen Y moves the top half down");
    output.expect(32, 54, blue, "the lower half is still sampled below the shifted border");

    ScreenBlur zoom;
    zoom.order = blur.order;
    zoom.scale = 0.5f;
    zoom.steps = 1;
    backend->beginFrame();
    draw(*backend, Red, 2);
    draw(*backend, BlueQuarter, 3);
    backend->addScreenBlur(zoom);
    output.finish(*backend);
    output.expect(45, 32, blue, "screen scale transforms sample positions around the center");
    output.expect(60, 32, blue, "the shrunken quad keeps the original color outside its bounds");

    blur.steps = 1;
    ScreenBlur rotate;
    rotate.order = blur.order;
    rotate.angle = 1.570796327f;
    rotate.steps = 1;
    for (bool reverse : {false, true})
    {
        backend->beginFrame();
        draw(*backend, Red, 2);
        draw(*backend, BlueRight, 3);
        backend->addScreenBlur(reverse ? rotate : blur);
        backend->addScreenBlur(reverse ? blur : rotate);
        output.finish(*backend);
        output.expect(32, 40, reverse ? blue : red, "same-layer blur events keep submission order and capture the preceding result");
    }

    backend->beginFrame();
    draw(*backend, Green, 2);
    backend->addScreenBlur(blur);
    backend->holdFrame();
    backend->endFrame(width, height);
    require(output.read(*backend) == FrameRead::Unchanged, "hold discards the pending screen blur");
    backend->beginFrame();
    draw(*backend, Red, 2);
    draw(*backend, BlueRight, 3);
    blur.steps = 0;
    backend->addScreenBlur(blur);
    output.finish(*backend);
    output.expect(38, 32, blue, "the next frame neither replays a held blur nor applies a zero-step blur");

    std::puts("PASS: Vulkan screen copies, water, reflection, restored feedback and screen blur");
}
