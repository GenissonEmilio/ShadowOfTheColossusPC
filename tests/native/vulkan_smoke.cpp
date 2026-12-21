// ROM-free pixel checks for the native Vulkan renderer. No surface or window is needed.
#include "vulkan/vk_backend.h"
#include "vulkan/vk_alpha_groups.h"
#include "native_history_state.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace
{
using namespace native_renderer;
using native_renderer::detail::Backend;

using Pixel = std::array<uint8_t, 4>;
constexpr Pixel red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255};
constexpr Pixel yellow{255, 255, 0, 255}, magenta{255, 0, 255, 255};
constexpr uint32_t width = 62, height = 46;
constexpr float projection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
constexpr float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

enum : uint64_t
{
    texture = 1, halfAlphaTexture, mipAlphaTexture, lateTexture,
    textured, nearRed, farBlue, farGreen, halfAlphaRed, transparentRed, farBlendBackground, overlap, transient, skinned,
    skyTop, skyBottom, fogNear, fogMiddle, fogFar, fogLate, focusLeft, focusRight, glowLayer, bloomNear, bloomLeft, bloomLate,
    drawPreparationMesh, eyeRigid, eyeSkinned, phaseOverlap, phaseProbe, phaseFirstTriangle, skyCloud, skyAlphaTexture, skyPillar,
    mirrorLeft, mirrorRight, mirrorQuad
};

struct Image
{
    std::vector<uint8_t> pixels;
    uint32_t w = 0, h = 0;
    uint64_t revision = 0;

    FrameRead read(Backend &backend)
    {
        backend.finishFrames();
        return backend.readFrame(pixels, w, h, &revision);
    }
};

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

void pixel(const Image &image, uint32_t x, uint32_t y, const Pixel &expected, const char *message)
{
    require(x < image.w && y < image.h && image.pixels.size() == size_t(image.w) * image.h * 4,
            "valid tightly packed RGBA8 image");
    const auto *p = &image.pixels[(size_t(y) * image.w + x) * 4];
    for (size_t channel = 0; channel < expected.size(); ++channel)
    {
        if (std::abs(int(p[channel]) - int(expected[channel])) > 1)
        {
            std::fprintf(stderr, "At (%u,%u) got %u,%u,%u,%u, expected %u,%u,%u,%u\n", x, y,
                         unsigned(p[0]), unsigned(p[1]), unsigned(p[2]), unsigned(p[3]),
                         unsigned(expected[0]), unsigned(expected[1]), unsigned(expected[2]), unsigned(expected[3]));
            require(false, message);
        }
    }
}

std::array<Vertex, 3> triangle(float w, Pixel color)
{
    // Positions are perspective-scaled. UVs describe the whole picture, v down.
    const auto vertex = [w, color](float x, float y, float u, float v)
    {
        return Vertex{x * w, y * w, w, 0, 0, 1, u, v, color[0], color[1], color[2], color[3]};
    };
    return {vertex(-1, -1, 0, 1), vertex(3, -1, 2, 1), vertex(-1, 3, 0, -1)};
}

void upload(Backend &backend, uint64_t mesh, float w, Pixel color)
{
    const auto vertices = triangle(w, color);
    backend.uploadMesh(mesh, vertices.data(), uint32_t(vertices.size()), false);
    require(backend.hasMesh(mesh), "persistent mesh uploaded");
}

void uploadRect(Backend &backend, uint64_t mesh, float w, Pixel color, float left, float right,
                float bottom = -1.0f, float top = 1.0f)
{
    const auto vertex = [w, color](float x, float y) {
        return Vertex{x * w, y * w, w, 0, 0, 1, 0, 0, color[0], color[1], color[2], color[3]};
    };
    const std::array<Vertex, 6> box = {
        vertex(left, bottom), vertex(right, bottom), vertex(left, top),
        vertex(left, top), vertex(right, bottom), vertex(right, top),
    };
    backend.uploadMesh(mesh, box.data(), static_cast<uint32_t>(box.size()), false);
    require(backend.hasMesh(mesh), "effect mesh uploaded");
}

void draw(Backend &backend, uint64_t mesh, uint32_t order, DrawState state = {})
{
    state.order = order;
    backend.draw(mesh, state.screen && !state.screenDepthTest ? identity : projection, state);
}

void publish(Backend &backend, Image &image, uint32_t w = width, uint32_t h = height)
{
    backend.endFrame(w, h);
    require(image.read(backend) == FrameRead::Updated && image.w == w && image.h == h,
            "new frame published at the requested size");
}

void testMirrorRipple(Backend &backend, Image &image)
{
    uploadRect(backend, mirrorLeft, 1, red, -1, 0);
    uploadRect(backend, mirrorRight, 1, blue, 0, 1);
    uploadRect(backend, mirrorQuad, 1, {128, 128, 128, 128}, -1, 1);
    DrawState source;
    source.reflectionSource = true;
    source.blend = Blend::Opaque;
    DrawState mirror;
    mirror.reflectionSample = true;
    mirror.blend = Blend::Opaque;
    // This phase shifts band 15 to blue and leaves band 16 on red at x=253.
    mirror.mirrorRipple[0] = 2.0f;
    mirror.mirrorRipple[1] = 64.0f;
    backend.beginFrame();
    draw(backend, mirrorLeft, 12, source);
    draw(backend, mirrorRight, 12, source);
    draw(backend, mirrorQuad, 15, mirror);
    publish(backend, image, 512, 512);

    pixel(image, 253, 254, blue, "the mirror keeps the upper strip shifted");
    pixel(image, 253, 255, {64, 0, 191, 255}, "the mirror filters toward the lower strip");
    pixel(image, 253, 256, {191, 0, 64, 255}, "the mirror filters toward the upper strip");
    pixel(image, 253, 257, red, "the mirror keeps the lower strip shifted");
}

void testDrawPreparation(Backend &backend, Image &image)
{
    upload(backend, drawPreparationMesh, 1.0f, {0, 0, 255, 128});
    auto vertices = triangle(1.0f, {128, 128, 128, 128});
    vertices[1].x = vertices[1].z;
    vertices[2].y = vertices[2].z;
    for (auto &vertex : vertices)
        vertex.u = vertex.v = 0.25f;

    backend.beginFrame();
    auto *frameVertices = backend.frameMesh(uint32_t(vertices.size()));
    require(frameVertices != nullptr, "draw preparation transient vertices allocated");
    std::copy(vertices.begin(), vertices.end(), frameVertices);
    backend.commitFrameMesh(drawPreparationMesh, uint32_t(vertices.size()), 0);

    DrawState sampled;
    sampled.blend = Blend::Opaque;
    sampled.texture = texture;
    sampled.uvOffset[0] = 1.0f;
    std::array<float, 16> clip;
    std::copy_n(projection, clip.size(), clip.begin());
    clip[0] = 1.0f / 3.0f;
    clip[8] = -2.0f / 3.0f;
    backend.draw(drawPreparationMesh, clip.data(), sampled);

    sampled.clamp = 1;
    clip[8] = 0.0f;
    backend.draw(drawPreparationMesh, clip.data(), sampled);

    sampled.lodK = 1.0f;
    sampled.lodScale = 0.0f;
    sampled.maxLod = 1.0f;
    sampled.opacity = 0.5f;
    clip[8] = 2.0f / 3.0f;
    backend.draw(drawPreparationMesh, clip.data(), sampled);
    publish(backend, image);
    pixel(image, 10, 34, red, "the transient mesh takes precedence and its scrolled U coordinate repeats");
    pixel(image, 31, 34, green, "the same texture ID uses the next draw's clamp sampler");
    pixel(image, 51, 34, {255, 0, 255, 128}, "the same texture and sampler use each draw's mip and opacity");

    backend.beginFrame();
    sampled.texture = 0;
    sampled.opacity = 1.0f;
    draw(backend, drawPreparationMesh, 0, sampled);
    publish(backend, image);
    pixel(image, 31, 34, blue, "the next frame resolves the persistent mesh again");
}

void testSkinning(Backend &backend, Image &image)
{
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    require(backend.canSkin(), "desktop Vulkan provides GPU skinning");
    std::array<SkinVertex, 3> vertices{};
    vertices[0].x = -0.18f;
    vertices[1].x = 0.18f;
    vertices[0].y = vertices[1].y = -0.23f;
    vertices[2].y = 0.23f;
    for (auto &vertex : vertices)
    {
        vertex.z = vertex.nz = 1.0f;
        vertex.r = 255;
        vertex.a = 128;
        vertex.bone[1] = 4;
        vertex.weight[0] = 0.25f;
        vertex.weight[1] = 0.75f;
    }
    vertices[2].a = 64;
    const uint32_t indices[] = {2, 0, 1};
    backend.uploadSkinnedMesh(skinned, vertices.data(), uint32_t(vertices.size()), indices, 3);
    require(backend.hasMesh(skinned), "indexed skinned mesh uploaded");

    std::array<float, 32> bones{};
    std::copy_n(identity, 16, bones.begin());
    std::copy_n(identity, 16, bones.begin() + 16);
    backend.beginFrame();
    DrawState state;
    state.blend = Blend::Opaque;
    state.framebufferOnlyAlphaFail = true;
    state.alphaReference = 96;
    state.skinPaletteCount = 8;
    state.skinPalette = backend.framePalette(bones.data(), state.skinPaletteCount);
    require(state.skinPalette != 0, "stationary skin palette allocated");
    draw(backend, skinned, 1, state);

    bones[16 + 12] = -2.0f / 3.0f;
    const auto moving = backend.framePalette(bones.data(), state.skinPaletteCount);
    require(moving != 0 && moving != state.skinPalette, "moving skin palette allocated separately");
    state.skinPalette = moving;
    draw(backend, skinned, 1, state);
    bones[16 + 12] = 2.0f / 3.0f;
    backend.rewriteFramePalette(moving, bones.data(), state.skinPaletteCount);

    DrawState far;
    far.blend = Blend::Opaque;
    draw(backend, farBlue, 2, far);
    publish(backend, image);
    constexpr Pixel posedRed{255, 0, 0, 197};
    pixel(image, 15, 23, blue, "the superseded skinned pose leaves no depth or color");
    pixel(image, 31, 23, posedRed, "another draw retains its original palette and occludes farther geometry");
    pixel(image, 46, 23, posedRed, "the indexed draw uses both bone weights and the rewritten pose");
    pixel(image, 46, 19, blue, "skinned fragments below the alpha reference leave depth untouched");
#else
    require(!backend.canSkin(), "non-desktop Vulkan retains CPU posing");
    (void)image;
#endif
}

// Smooth fog follows SOTC_SMOOTH_FOG in this build ("" = the default, on).
void setSmoothFog(const char *value)
{
#if defined(_WIN32)
    _putenv_s("SOTC_SMOOTH_FOG", value);
#else
    if (*value)
        setenv("SOTC_SMOOTH_FOG", value, 1);
    else
        unsetenv("SOTC_SMOOTH_FOG");
#endif
}

void testEyeClipping(Backend &backend, Image &image)
{
    // Projection maps Z to W. From the behind-eye tip to either base
    // corner, W reaches .1 at t=2/11. The clipped top is at Y/W=2/11,
    // between rows 18 and 19. The base remains at Y/W=-.8.
    const std::array<Vertex, 3> vertices = {{
        {0, .2f, -.1f, 0, 0, 1, 0, 0, 255, 0, 0, 128},
        {-.8f, -.8f, 1, 0, 0, 1, 0, 0, 255, 0, 0, 128},
        {.8f, -.8f, 1, 0, 0, 1, 0, 0, 255, 0, 0, 128},
    }};
    backend.uploadMesh(eyeRigid, vertices.data(), 3, false);
    std::array<float, 16> pose{};
    std::copy_n(identity, 16, pose.begin());
    pose[14] = -.5f;
    if (backend.canSkin())
    {
        std::array<SkinVertex, 3> skin{};
        for (size_t i = 0; i < skin.size(); ++i)
        {
            const auto &v = vertices[i];
            skin[i] = {v.x, v.y, v.z + .5f, 0, 0, 1, 0, 0, v.r, v.g, v.b, v.a, {0, 0, 0}, {1, 0, 0}};
        }
        const uint32_t indices[] = {1, 2, 0};
        backend.uploadSkinnedMesh(eyeSkinned, skin.data(), 3, indices, 3);
    }
    for (const auto mesh : {eyeRigid, eyeSkinned})
    {
        if (mesh == eyeSkinned && !backend.canSkin())
            continue;
        backend.beginFrame();
        DrawState model;
        model.blend = Blend::Opaque;
        model.writeDepth = true;
        if (mesh == eyeSkinned)
        {
            model.skinPaletteCount = 4;
            model.skinPalette = backend.framePalette(pose.data(), model.skinPaletteCount);
            require(model.skinPalette != 0, "eye-crossing pose allocated");
        }
        draw(backend, mesh, 1, model);
        DrawState background;
        background.blend = Blend::Opaque;
        draw(backend, farBlue, 2, background);
        publish(backend, image);
        pixel(image, 31, 18, blue, "no stretched tip above the near-plane cut");
        pixel(image, 31, 19, red, "the visible edge survives clipping behind the eye");
        pixel(image, 31, 34, red, "the lower face occludes the background");
        pixel(image, 31, 43, blue, "the face ends at its original base");
    }

    // The GS's screen-linear fog (Smooth fog off).
    setSmoothFog("0");
    backend.beginFrame();
    Fog fog;
    fog.vertexFog = true;
    fog.base = 159.0f;
    fog.scale = 0.096f;
    backend.setFog(fog);
    DrawState model;
    model.blend = Blend::Opaque;
    draw(backend, eyeRigid, 1, model);
    publish(backend, image);
    // The projected tip and base are at rows 69 and 41.4, with fog
    // factors 255 and 159.096. The sample at y=19.5 interpolates to 83.
    pixel(image, 31, 19, {83, 0, 0, 255}, "vertex fog stays screen-linear through the near-plane cut");
    setSmoothFog("");
}

void testAlphaPhasePairing(Backend &backend)
{
    constexpr std::array<uint32_t, 12> indices = {2, 0, 1, 5, 3, 4, 8, 6, 7, 11, 9, 10};
    std::array<Vertex, indices.size()> vertices{};
    const std::array faces = {triangle(4, {0, 0, 255, 96}), triangle(1, {255, 0, 0, 96}),
                              triangle(1, {0, 255, 0, 96}), triangle(0.8f, {255, 255, 0, 96})};
    for (size_t face = 0; face < faces.size(); ++face)
    {
        auto *out = vertices.data() + face * 3;
        std::copy(faces[face].begin(), faces[face].end(), out);
        out[face % 3].a = 24;
        out[(face + 1) % 3].a = 126;
    }
    // The final triangle crosses the near plane. The two middle triangles
    // overlap at equal depth and use different interpolated alpha values.
    vertices[9].z = 0.06f;
    vertices[9].x *= 0.06f / 0.8f;
    vertices[9].y *= 0.06f / 0.8f;
    upload(backend, phaseProbe, 1.5f, {255, 0, 255, 128});

    std::array<SkinVertex, indices.size()> skin{};
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        const auto &v = vertices[i];
        skin[i] = {v.x, v.y, v.z, v.nx, v.ny, v.nz, v.u, v.v, v.r, v.g, v.b, v.a,
                   {0.0f, 4.0f, 0.0f}, {0.25f, 0.75f, 0.0f}};
    }
    std::array<float, 32> bones{};
    std::copy_n(identity, 16, bones.begin());
    std::copy_n(identity, 16, bones.begin() + 16);
    bones[28] = 0.08f;

    DrawState opaque;
    opaque.blend = Blend::Opaque;
    Image reference, grouped;
    for (bool skinnedMesh : {false, true})
    {
        if (skinnedMesh && !backend.canSkin())
            continue;
        for (size_t i = 0; i < faces.size(); ++i)
        {
            const uint64_t id = phaseFirstTriangle + i;
            if (skinnedMesh)
                backend.uploadSkinnedMesh(id, skin.data(), uint32_t(skin.size()), indices.data() + i * 3, 3);
            else
            {
                const std::array<Vertex, 3> face = {vertices[indices[i * 3]], vertices[indices[i * 3 + 1]], vertices[indices[i * 3 + 2]]};
                backend.uploadMesh(id, face.data(), uint32_t(face.size()), false);
            }
            require(backend.hasMesh(id), "individual alpha phase reference triangle uploaded");
        }
        for (uint32_t triangles : {2u, 3u, 4u})
        {
            const uint32_t count = triangles * 3;
            if (skinnedMesh)
            {
                backend.uploadSkinnedMesh(phaseOverlap, skin.data(), uint32_t(skin.size()), indices.data(), count);
                require(backend.hasMesh(phaseOverlap), "indexed alpha phase skin mesh uploaded");
            }
            for (const Blend blend : {Blend::Normal, Blend::Additive, Blend::Subtract})
            {
                const auto render = [&](Image &output, bool group) {
                    backend.beginFrame();
                    if (group && !skinnedMesh)
                    {
                        auto *buffer = backend.frameMesh(count);
                        require(buffer != nullptr, "indexed alpha phase vertex allocation");
                        std::copy_n(vertices.data(), count, buffer);
                        uint32_t base = 0;
                        auto *indexBuffer = backend.frameMeshIndices(count, base);
                        require(indexBuffer != nullptr, "indexed alpha phase index allocation");
                        std::transform(indices.begin(), indices.begin() + count, indexBuffer, [base](uint32_t index) { return base + index; });
                        backend.commitFrameMesh(phaseOverlap, count, count);
                    }
                    DrawState mixed;
                    mixed.blend = blend;
                    mixed.framebufferOnlyAlphaFail = true;
                    mixed.alphaReference = 64;
                    mixed.writeDepth = true;
                    if (skinnedMesh)
                    {
                        mixed.skinPaletteCount = 8;
                        mixed.skinPalette = backend.framePalette(bones.data(), mixed.skinPaletteCount);
                        require(mixed.skinPalette != 0, "indexed alpha phase palette allocation");
                    }
                    draw(backend, farBlue, 0, opaque);
                    if (group)
                        draw(backend, phaseOverlap, 1, mixed);
                    else
                        for (uint32_t triangle = 0; triangle < triangles; ++triangle)
                            draw(backend, phaseFirstTriangle + triangle, 1, mixed);
                    draw(backend, phaseProbe, 2, opaque);
                    publish(backend, output);
                };
                render(reference, false);
                render(grouped, true);
                if (grouped.pixels != reference.pixels)
                    std::fprintf(stderr, "FB_ONLY alpha phase mismatch: skinned=%u triangles=%u blend=%u\n",
                                 unsigned(skinnedMesh), triangles, unsigned(blend));
                require(grouped.pixels == reference.pixels, "grouped framebuffer-only alpha matches ordered color and depth draws");
            }
        }
    }
}

void testDisjointAlphaGroups(Backend &backend)
{
    using namespace native_renderer::vulkan;
    using Phase = std::array<uint32_t, 3>; // depth-only, first vertex, vertex count
    constexpr std::array<uint32_t, 9> indices = {2, 0, 1, 5, 3, 4, 8, 6, 7};
    constexpr std::array mergedPhases = {Phase{0, 0, 9}, Phase{1, 0, 9}};
    constexpr std::array pairedPhases = {Phase{0, 0, 3}, Phase{1, 0, 6}, Phase{0, 3, 6}, Phase{1, 6, 3}};
    constexpr std::array partialPhases = {Phase{0, 0, 6}, Phase{1, 0, 9}, Phase{0, 6, 3}};
    constexpr std::array stripPhases = {Phase{0, 0, 3}, Phase{1, 0, 9}, Phase{0, 3, 6}};
    const auto fixture = [](std::array<float, 3> centers) {
        constexpr std::array colors = {Pixel{255, 0, 0, 128}, Pixel{0, 255, 0, 128}, Pixel{0, 0, 255, 128}};
        std::array<Vertex, 9> vertices;
        for (uint32_t face = 0; face < centers.size(); ++face)
        {
            const float w = 1.4f - face * 0.2f;
            auto tri = triangle(w, colors[face]);
            for (auto &v : tri)
            {
                v.x = centers[face] * w + (v.x - w) * 0.08f;
                v.y = (v.y - w) * 0.3f;
            }
            tri[0].a = 24;
            tri[1].a = 96;
            std::copy(tri.begin(), tri.end(), vertices.begin() + face * 3);
        }
        return vertices;
    };
    const auto verify = [&](const std::array<Vertex, 9> &vertices, uint32_t saved, std::span<const Phase> expected) {
        for (bool indexed : {false, true})
        {
            std::vector<AlphaGroup> groups;
            require(appendDisjointAlphaGroups(reinterpret_cast<const uint8_t *>(vertices.data()),
                        indexed ? reinterpret_cast<const uint8_t *>(indices.data()) : nullptr,
                        3, projection, width, height, groups) == saved, "disjoint alpha planner saves the expected draws");
            std::vector<Phase> phases;
            recordPairedAlphaPhases(3, groups, [&](bool depth, uint32_t first, uint32_t count) {
                phases.push_back({depth, first, count});
            });
            require(std::equal(phases.begin(), phases.end(), expected.begin(), expected.end()),
                    "disjoint alpha planner records exactly the expected color and depth phases");
        }

        backend.uploadMesh(phaseOverlap, vertices.data(), uint32_t(vertices.size()), false);
        for (uint32_t i = 0; i < 3; ++i)
            backend.uploadMesh(phaseFirstTriangle + i, vertices.data() + i * 3, 3, false);
        DrawState opaque, mixed;
        opaque.blend = Blend::Opaque;
        mixed.framebufferOnlyAlphaFail = true;
        mixed.alphaReference = 64;

        Image reference, grouped;
        for (bool batch : {false, true})
        {
            backend.beginFrame();
            draw(backend, farBlue, 0, opaque);
            if (batch)
                draw(backend, phaseOverlap, 1, mixed);
            else
                for (uint32_t i = 0; i < 3; ++i)
                    draw(backend, phaseFirstTriangle + i, 1, mixed);
            draw(backend, phaseProbe, 2, opaque);
            publish(backend, batch ? grouped : reference);
        }
        require(grouped.pixels == reference.pixels, "disjoint alpha grouping preserves every color and depth probe pixel");
    };

    const auto disjoint = fixture({-0.66f, 0.0f, 0.66f});
    verify(disjoint, 2, mergedPhases);
    verify(fixture({0.0f, 0.0f, 0.0f}), 0, pairedPhases);
    auto strip = fixture({-0.66f, -0.66f, 0.66f});
    for (uint32_t i = 0; i < 2; ++i)
    {
        strip[i + 3].x = strip[i + 1].x;
        strip[i + 3].y = strip[i + 1].y;
        strip[i + 3].z = strip[i + 1].z;
    }
    verify(strip, 1, stripPhases);
    auto clipped = disjoint;
    clipped[3].z = 0.06f;
    verify(clipped, 0, pairedPhases);
    clipped = disjoint;
    clipped[6].z = 0.06f;
    verify(clipped, 1, partialPhases);
}
}

int main()
{
    std::string error;
    {
        native_renderer::vulkan::Context probe;
        if (!probe.initialize({}, error))
        {
            std::fprintf(stderr, "SKIP: Vulkan device unavailable: %s\n", error.c_str());
            return 77;
        }
    }
    std::unique_ptr<Backend> backend(native_renderer::detail::createVulkanBackend(error));
    require(backend != nullptr, error.c_str());

    Image image;
    require(image.read(*backend) == FrameRead::Missing, "no frame before the first submission");
    constexpr uint8_t texels[] = {
        255, 0, 0, 128,   0, 255, 0, 128,
        0, 0, 255, 128,   255, 255, 0, 128,
        255, 0, 255, 128 // 1x1 mip level
    };
    constexpr uint8_t halfAlpha[] = {255, 0, 0, 64};
    backend->uploadTexture(texture, 2, 2, texels, 2);
    backend->uploadTexture(halfAlphaTexture, 1, 1, halfAlpha, 1);
    require(backend->hasTexture(texture) && backend->hasTexture(halfAlphaTexture), "textures uploaded");
    upload(*backend, textured, 2, {128, 128, 128, 128});
    upload(*backend, nearRed, 0.5f, {255, 0, 0, 128});
    upload(*backend, farBlue, 4, {0, 0, 255, 128});
    upload(*backend, farGreen, 4, {0, 255, 0, 128});
    upload(*backend, halfAlphaRed, 1, {128, 128, 128, 64});
    upload(*backend, transparentRed, 1, {255, 0, 0, 0});
    upload(*backend, farBlendBackground, 4, {128, 0, 255, 128});
    DrawState mirrorSource, mirrorSample;
    mirrorSource.blend = mirrorSample.blend = Blend::Opaque;
    mirrorSource.reflectionSource = true;
    mirrorSample.reflectionSample = true;
    backend->beginFrame();
    draw(*backend, nearRed, 0, mirrorSource);
    draw(*backend, textured, 1, mirrorSample);
    publish(*backend, image);
    pixel(image, 31, 23, red, "the first frame can bind the transient reflection descriptor");

    testMirrorRipple(*backend, image);
    testSkinning(*backend, image);
    testEyeClipping(*backend, image);
    testDrawPreparation(*backend, image);
    testAlphaPhasePairing(*backend);
    testDisjointAlphaGroups(*backend);

    DrawState opaque;
    opaque.blend = Blend::Opaque;
    DrawState lateSample = opaque;
    lateSample.texture = lateTexture;
    lateSample.clamp = 3;
    const auto drawWithLateTexture = [&](const Pixel &expected) {
        backend->beginFrame();
        draw(*backend, textured, 1, lateSample);
        draw(*backend, farBlue, 2, opaque);
        publish(*backend, image);
        pixel(image, 31, 23, expected, "model texture availability preserves geometry and depth");
    };
    constexpr Pixel vertexGray{128, 128, 128, 255};
    require(!backend->hasTexture(lateTexture), "model texture starts missing");
    drawWithLateTexture(vertexGray);
    constexpr uint8_t greenTexel[] = {0, 255, 0, 128};
    backend->uploadTexture(lateTexture, 1, 1, greenTexel, 1);
    require(backend->hasTexture(lateTexture), "model texture becomes available");
    drawWithLateTexture(green);
    constexpr uint8_t supersededTexel[] = {0, 0, 255, 128};
    backend->uploadTexture(lateTexture, 1, 1, supersededTexel, 1);
    constexpr uint8_t replacementTexel[] = {255, 0, 255, 128};
    backend->uploadTexture(lateTexture, 1, 1, replacementTexel, 1);
    drawWithLateTexture(magenta);
    backend->uploadTexture(lateTexture, 0, 1, greenTexel, 1);
    require(!backend->hasTexture(lateTexture), "failed texture replacement removes the texture");
    drawWithLateTexture(vertexGray);

    DrawState sampled = opaque;
    sampled.texture = texture;
    sampled.clamp = 3;
    backend->beginFrame();
    draw(*backend, textured, 1, sampled);
    publish(*backend, image);
    pixel(image, 15, 11, red, "texture top left");
    pixel(image, 46, 11, green, "texture top right");
    pixel(image, 15, 34, blue, "texture bottom left");
    pixel(image, 46, 34, yellow, "texture bottom right");
    require(image.read(*backend) == FrameRead::Unchanged, "frame revision stays unchanged between submissions");

    backend->beginFrame();
    draw(*backend, textured, 1, sampled);
    publish(*backend, image, 63, 47);
    pixel(image, 31, 23, {128, 128, 64, 255}, "linear sampling between four texture centers after odd resize");

    sampled.maxLod = 1;
    backend->beginFrame();
    draw(*backend, textured, 1, sampled);
    publish(*backend, image);
    pixel(image, 31, 23, magenta, "GS perspective selects uploaded mip level");

    backend->beginFrame();
    draw(*backend, nearRed, 2, opaque);
    draw(*backend, farGreen, 3, opaque);
    draw(*backend, farBlue, 1, opaque); // Submitted last, drawn first by layer order.
    publish(*backend, image);
    pixel(image, 31, 23, red, "near depth wins against later far geometry");

    DrawState noDepthWrite = opaque;
    noDepthWrite.noDepthWrite = true;
    backend->beginFrame();
    draw(*backend, nearRed, 1, noDepthWrite);
    draw(*backend, farBlue, 2, opaque);
    draw(*backend, farGreen, 2, opaque);
    publish(*backend, image);
    pixel(image, 31, 23, green, "depth write can be disabled and equal depths retain submission order");

    backend->beginFrame();
    draw(*backend, nearRed, 63, noDepthWrite);
    draw(*backend, farGreen, 63, noDepthWrite);
    draw(*backend, farBlue, 3, noDepthWrite);
    publish(*backend, image);
    pixel(image, 31, 23, green, "layer 63 preserves arrival order after sorting earlier layers");

    backend->beginFrame();
    draw(*backend, farBlue, UINT32_MAX, noDepthWrite);
    draw(*backend, farGreen, 64, noDepthWrite);
    draw(*backend, nearRed, UINT32_MAX, noDepthWrite);
    draw(*backend, farGreen, 63, noDepthWrite);
    publish(*backend, image);
    pixel(image, 31, 23, red, "overflow layers sort numerically and preserve equal-order draws");

    DrawState sprite = opaque;
    sprite.screen = true;
    for (bool depthTest : {false, true})
    {
        sprite.screenDepthTest = depthTest;
        backend->beginFrame();
        draw(*backend, nearRed, 1, opaque);
        draw(*backend, farBlue, 2, sprite);
        publish(*backend, image);
        pixel(image, 31, 23, depthTest ? red : blue, "only the depth-tested sprite is occluded by nearer geometry");
    }

    backend->beginFrame();
    draw(*backend, transparentRed, 1, opaque);
    draw(*backend, farBlue, 2, opaque);
    publish(*backend, image);
    pixel(image, 31, 23, blue, "cutout leaves both color and depth clear");

    DrawState framebufferOnly = opaque;
    framebufferOnly.framebufferOnlyAlphaFail = true;
    framebufferOnly.alphaReference = 64;
    backend->beginFrame();
    draw(*backend, transparentRed, 1, framebufferOnly);
    publish(*backend, image);
    pixel(image, 31, 23, {255, 0, 0, 0}, "FB_ONLY keeps color even below the normal cutout threshold");

    for (bool passesAlpha : {false, true})
    {
        backend->beginFrame();
        draw(*backend, passesAlpha ? nearRed : transparentRed, 1, framebufferOnly);
        draw(*backend, farBlue, 2, opaque);
        publish(*backend, image);
        pixel(image, 31, 23, passesAlpha ? red : blue, "FB_ONLY writes depth only when GEQUAL alpha passes");
    }

    const auto front = triangle(1, {255, 0, 0, 128});
    for (const auto backAlpha : {uint8_t{0}, uint8_t{128}})
    {
        const auto back = triangle(4, {0, 0, 255, backAlpha});
        const std::array<Vertex, 6> overlapping = {front[0], front[1], front[2], back[0], back[1], back[2]};
        backend->uploadMesh(overlap, overlapping.data(), uint32_t(overlapping.size()), false);
        backend->beginFrame();
        draw(*backend, overlap, 1, framebufferOnly);
        publish(*backend, image);
        pixel(image, 31, 23, red, backAlpha == 0
            ? "Mixed FB_ONLY keeps near depth before the next primitive's low-alpha color"
            : "All-pass FB_ONLY keeps near depth before the next primitive");
    }

    DrawState blendedDepth = framebufferOnly;
    blendedDepth.blend = Blend::Normal;
    const auto far = triangle(4, {0, 0, 255, 128});
    const auto translucentFront = triangle(1, {255, 0, 0, 96});
    const auto failing = triangle(2, {0, 255, 0, 0});
    const std::array<Vertex, 9> translucentOverlap = {
        far[0], far[1], far[2], translucentFront[0], translucentFront[1], translucentFront[2], failing[0], failing[1], failing[2]
    };
    backend->uploadMesh(overlap, translucentOverlap.data(), uint32_t(translucentOverlap.size()), false);
    backend->beginFrame();
    draw(*backend, overlap, 1, blendedDepth);
    publish(*backend, image);
    pixel(image, 31, 23, {191, 0, 64, 191}, "FB_ONLY depth writers below alpha 128 keep farther color for blending");

    // Draw the same mixed mesh twice with different transforms and alpha references.
    auto adjacentOverlap = translucentOverlap;
    for (auto &vertex : adjacentOverlap)
        vertex.x = std::min(vertex.x, vertex.z);
    backend->uploadMesh(overlap, adjacentOverlap.data(), uint32_t(adjacentOverlap.size()), false);
    auto adjacent = blendedDepth;
    adjacent.order = 1;
    std::array<float, 16> halfProjection;
    std::copy_n(projection, halfProjection.size(), halfProjection.begin());
    halfProjection[0] = 0.5f;
    halfProjection[8] = -0.5f;
    backend->beginFrame();
    backend->draw(overlap, halfProjection.data(), adjacent);
    halfProjection[8] = 0.5f;
    adjacent.alphaReference = 112;
    backend->draw(overlap, halfProjection.data(), adjacent);
    draw(*backend, farGreen, 2, opaque);
    publish(*backend, image);
    pixel(image, 15, 23, {191, 0, 64, 191}, "the first FB_ONLY draw uses its own transform and alpha reference");
    pixel(image, 46, 23, green, "the second FB_ONLY draw leaves near depth untouched at its higher alpha reference");

    blendedDepth.alphaReference = 128;
    const auto equalDepth = triangle(1, {0, 255, 0, 64});
    const std::array<Vertex, 9> indexedOverlap = {
        front[0], front[1], front[2], far[0], far[1], far[2], equalDepth[0], equalDepth[1], equalDepth[2]
    };
    backend->beginFrame();
    auto *indexedVertices = backend->frameMesh(uint32_t(indexedOverlap.size()));
    require(indexedVertices != nullptr, "FB_ONLY transient vertices allocated");
    std::copy(indexedOverlap.begin(), indexedOverlap.end(), indexedVertices);
    constexpr std::array<uint32_t, 9> indexOrder = {3, 4, 5, 0, 1, 2, 6, 7, 8};
    uint32_t indexBase = 0;
    auto *overlapIndices = backend->frameMeshIndices(uint32_t(indexOrder.size()), indexBase);
    require(overlapIndices != nullptr, "FB_ONLY transient indices allocated");
    std::transform(indexOrder.begin(), indexOrder.end(), overlapIndices, [indexBase](uint32_t index) { return indexBase + index; });
    backend->commitFrameMesh(overlap, uint32_t(indexedOverlap.size()), uint32_t(indexOrder.size()));
    draw(*backend, overlap, 1, blendedDepth);
    draw(*backend, farGreen, 2, opaque);
    publish(*backend, image);
    pixel(image, 31, 23, {128, 128, 0, 128}, "FB_ONLY prepass preserves equal-depth index order and rejects later farther color");

    constexpr uint8_t mipAlpha[] = {
        255, 0, 0, 128,   255, 0, 0, 128,
        255, 0, 0, 128,   255, 0, 0, 128,
        255, 0, 0, 32,
    };
    backend->uploadTexture(mipAlphaTexture, 2, 2, mipAlpha, 2);
    auto mipTest = framebufferOnly;
    mipTest.texture = mipAlphaTexture;
    mipTest.lodK = 1.0f;
    mipTest.lodScale = 0.0f;
    for (const auto maxLod : {0.0f, 1.0f})
    {
        mipTest.maxLod = maxLod;
        backend->beginFrame();
        draw(*backend, textured, 1, mipTest);
        draw(*backend, farBlue, 2, opaque);
        publish(*backend, image);
        pixel(image, 31, 23, maxLod == 0.0f ? red : blue, "FB_ONLY tests alpha from the mip selected for the draw");
    }

    constexpr std::array<Blend, 3> modes = {Blend::Normal, Blend::Additive, Blend::Subtract};
    // GS texture alpha 0x40 times vertex alpha 0x40 gives a blend alpha of about 0.25.
    constexpr std::array<Pixel, 3> blends = {Pixel{160, 0, 191, 64}, Pixel{192, 0, 255, 64}, Pixel{64, 0, 255, 64}};
    constexpr std::array<const char *, 3> messages = {"normal alpha blend", "additive alpha blend", "subtract alpha blend"};
    for (size_t i = 0; i < modes.size(); ++i)
    {
        DrawState shade;
        shade.texture = halfAlphaTexture;
        shade.blend = modes[i];
        backend->beginFrame();
        draw(*backend, halfAlphaRed, 2, shade);
        draw(*backend, farBlendBackground, 1, opaque); // Layer order must also hold when a draw reads destination color.
        publish(*backend, image);
        pixel(image, 31, 23, blends[i], messages[i]);
    }

    backend->beginFrame();
    const auto vertices = triangle(1, {255, 0, 0, 128});
    auto *mesh = backend->frameMesh(3);
    require(mesh != nullptr, "transient vertex data allocated");
    std::copy(vertices.begin(), vertices.end(), mesh);
    uint32_t base = 0;
    auto *indices = backend->frameMeshIndices(3, base);
    require(indices != nullptr, "transient index data allocated");
    indices[0] = base + 2;
    indices[1] = base;
    indices[2] = base + 1;
    backend->commitFrameMesh(transient, 3, 3);
    draw(*backend, transient, 1, opaque);
    publish(*backend, image);
    pixel(image, 31, 23, red, "indexed transient mesh produces its expected pixels");

    const Image previous = image;
    backend->beginFrame();
    draw(*backend, farBlue, 1, opaque);
    backend->holdFrame();
    backend->endFrame(25, 31);
    require(image.read(*backend) == FrameRead::Unchanged && previous.revision == image.revision &&
            previous.w == image.w && previous.h == image.h && previous.pixels == image.pixels,
            "held frame keeps the last complete output");

    // Deliberately submit the sky on a later layer. Fog builds its backdrop
    // independently of the scene pass and keeps the depth through the resume.
    uploadRect(*backend, skyTop, 1.0f, {0, 0, 255, 128}, -1, 1, 0, 1);
    uploadRect(*backend, skyBottom, 1.0f, {0, 255, 0, 128}, -1, 1, -1, 0);
    uploadRect(*backend, fogNear, 0.5f, {255, 0, 0, 128}, -1, -1.0f / 3);
    uploadRect(*backend, fogMiddle, 3.4f, {255, 0, 0, 128}, -1.0f / 3, 1.0f / 3);
    uploadRect(*backend, fogFar, 6.5f, {255, 0, 0, 128}, 1.0f / 3, 1);
    upload(*backend, fogLate, 12, {255, 255, 0, 128});
    DrawState backdrop = opaque;
    backdrop.background = true;
    Fog fog;
    fog.enabled = true;
    fog.start = 1.0f;
    fog.width = 4.0f;
    fog.steps = 4;
    backend->beginFrame();
    backend->setFog(fog);
    draw(*backend, skyTop, 50, backdrop);
    draw(*backend, skyBottom, 50, backdrop);
    draw(*backend, fogLate, 50, backdrop);
    draw(*backend, fogNear, 2, opaque);
    draw(*backend, fogMiddle, 2, opaque);
    draw(*backend, fogFar, 2, opaque);
    draw(*backend, fogLate, 5, opaque);
    publish(*backend, image);
    pixel(image, 5, 6, red, "near geometry stays outside the depth fog");
    pixel(image, 31, 6, {128, 0, 128, 255}, "middle distance uses the quantized fog slice and top sky color");
    pixel(image, 56, 6, blue, "far geometry fades into the nearest layer-1 surface, even when a farther one is drawn later");
    pixel(image, 56, 38, green, "backdrop sampling preserves the native top-row-first coordinates");

#if !defined(__ANDROID__)
    constexpr uint32_t wide = 1024, pillarX = 128;
    const float pillarLeft = -1.0f + 2.0f * pillarX / wide;
    // This pillar lies outside the two source pixels read by the old center sample.
    uploadRect(*backend, skyPillar, 1.0f, {255, 0, 0, 128}, pillarLeft, pillarLeft + 2.0f / wide);
    backend->beginFrame();
    backend->setFog(fog);
    draw(*backend, skyPillar, 1, backdrop);
    publish(*backend, image, wide, 512);
    pixel(image, pillarX + 1u, 256, {56, 0, 0, 255}, "the reduced wide fog backdrop retains thin pillar coverage");
    pixel(image, pillarX - 8u, 256, {0, 0, 0, 255}, "the filtered backdrop keeps the adjacent sky clear");
#endif

    auto noFog = fog;
    noFog.enabled = false;
    backend->beginFrame();
    backend->setFog(noFog);
    draw(*backend, skyTop, 1, backdrop);
    draw(*backend, skyBottom, 1, backdrop);
    draw(*backend, fogLate, 1, backdrop);
    draw(*backend, fogFar, 2, opaque);
    publish(*backend, image);
    pixel(image, 5, 6, blue, "with fog disabled a far backdrop cannot overwrite nearer scenery");
    pixel(image, 56, 6, red, "with fog disabled the world still receives fresh depth");

    fog.steps = 0;
    DrawState fogged = opaque;
    fogged.fogged = true;
    backend->beginFrame();
    backend->setFog(fog);
    draw(*backend, skyTop, 50, backdrop);
    draw(*backend, skyBottom, 50, backdrop);
    draw(*backend, fogMiddle, 5, fogged);
    publish(*backend, image, 48, 40);
    pixel(image, 24, 4, {102, 0, 153, 255}, "explicitly fogged draws sample the backdrop after resizing");
    pixel(image, 4, 34, green, "the backdrop fills untouched pixels");

    constexpr uint8_t transparentCloud[] = {0, 255, 255, 0};
    backend->uploadTexture(skyAlphaTexture, 1, 1, transparentCloud, 1);
    upload(*backend, skyCloud, 0.5f, {128, 128, 128, 128});
    DrawState cloud = backdrop;
    cloud.screen = false;
    cloud.texture = skyAlphaTexture;
    cloud.framebufferOnlyAlphaFail = true;
    cloud.alphaReference = 255;
    const auto renderCloud = [&](bool fogEnabled, const Pixel &expected, const char *message, float cloudNear = 0.1f) {
        Fog cloudFog = fog;
        cloudFog.enabled = fogEnabled;
        backend->beginFrame();
        backend->setFog(cloudFog);
        draw(*backend, skyTop, 1, backdrop);
        cloud.order = 1;
        backend->draw(skyCloud, projection, cloud, cloudNear);
        draw(*backend, fogFar, 2, opaque);
        publish(*backend, image);
        pixel(image, 5, 6, expected, message);
        pixel(image, 56, 6, red, "cloud alpha processing leaves foreground depth intact");
    };
    renderCloud(true, {0, 255, 255, 255}, "the fog backdrop retains cloud color on FB_ONLY alpha failure");
    renderCloud(false, {0, 255, 255, 0}, "the main picture retains cloud color on FB_ONLY alpha failure");
    renderCloud(true, blue, "geometry before the layer-1 near plane stays out of the backdrop", 1.0f);
    renderCloud(false, blue, "the layer-1 near plane also applies without distance fog", 1.0f);
    cloud.blend = Blend::Normal;
    renderCloud(true, blue, "FB_ONLY clouds still use source alpha for normal blending");
    cloud.blend = Blend::Opaque;
    cloud.framebufferOnlyAlphaFail = false;
    renderCloud(true, blue, "sky materials without FB_ONLY still discard transparent cutouts");

    uploadRect(*backend, focusLeft, 0.5f, {255, 0, 0, 128}, -1, 0);
    uploadRect(*backend, focusRight, 4.0f, {0, 0, 255, 128}, 0, 1);
    DepthOfField focus;
    focus.enabled = true;
    focus.zB = 1.0f;
    focus.focusZ = 1;
    focus.slices = 1;
    focus.rounds = 1;
    backend->beginFrame();
    backend->setDepthOfField(focus);
    draw(*backend, focusLeft, 2, opaque);
    draw(*backend, focusRight, 2, opaque);
    draw(*backend, fogLate, focus.order + 1, opaque);
    publish(*backend, image, 512, 512);
    pixel(image, 255, 256, red, "the near side of the focus boundary stays sharp");
    const auto *blurred = &image.pixels[(size_t{256} * image.w + 256) * 4];
    require(blurred[0] > 20 && blurred[0] < 128 && blurred[2] > 128 && blurred[2] < 235 && blurred[3] == 255,
            "only the far side of the focus boundary samples the blurred picture");
    pixel(image, 500, 256, blue, "depth-of-field reduction preserves flat colors away from the boundary");

    focus.rounds = 2;
    backend->beginFrame();
    backend->setDepthOfField(focus);
    draw(*backend, focusLeft, 2, opaque);
    draw(*backend, focusRight, 2, opaque);
    draw(*backend, fogLate, focus.order + 1, opaque);
    publish(*backend, image, 512, 512);
    const auto *quarterBlurred = &image.pixels[(size_t{256} * image.w + 260) * 4];
    require(quarterBlurred[0] >= 19 && quarterBlurred[0] <= 28 && quarterBlurred[3] == 255,
            "two DoF rounds reduce to 64 pixels before expanding");
    pixel(image, 255, 256, red, "near pixels stay sharp with two DoF rounds");


    upload(*backend, glowLayer, 2.0f, {0, 255, 0, 128});
    GlowComposite glow;
    glow.enabled = true;
    glow.rounds = 3;
    for (bool sharp : {true, false})
    {
        glow.amountA = sharp ? 0.5f : 0.0f;
        glow.amountB = sharp ? 0.0f : 0.5f;
        backend->beginFrame();
        backend->setGlowComposite(glow);
        draw(*backend, farBlue, 1, opaque);
        draw(*backend, focusLeft, 2, opaque);
        draw(*backend, glowLayer, glow.order, opaque);
        draw(*backend, farGreen, glow.order + 1, opaque);
        publish(*backend, image, 128, 96);
        pixel(image, 12, 48, red, "glow layer respects the picture depth");
        pixel(image, 115, 48, {0, 128, 128, 255}, sharp ? "sharp glow composites once" : "reduced glow composites once");
    }

    upload(*backend, bloomNear, 0.5f, {0, 0, 255, 128});
    uploadRect(*backend, bloomLeft, 0.5f, {0, 0, 255, 128}, -1, 0);
    uploadRect(*backend, bloomLate, 1.0f, {255, 0, 0, 128}, 0.5f, 1, 0.5f, 1);
    Bloom bloom;
    bloom.enabled = true;
    bloom.zB = 1.0f;
    bloom.color[1] = 1.0f;
    bloom.color[3] = 0.5f;
    DrawState bloomOverlay = opaque;
    bloomOverlay.screen = true;
    constexpr Pixel bloomed{0, 128, 255, 255};
    const auto drawBloom = [&](bool farHalf, uint32_t frameWidth = 128) {
        backend->beginFrame();
        backend->setBloom(bloom);
        draw(*backend, farHalf ? farBlue : bloomNear, 1, opaque);
        if (farHalf)
        {
            draw(*backend, bloomLeft, 2, opaque);
            draw(*backend, bloomLate, bloom.order + 1, bloomOverlay);
        }
        publish(*backend, image, frameWidth, 96);
    };
    drawBloom(true);
    pixel(image, 10, 58, blue, "bloom mask excludes near depth");
    pixel(image, 118, 58, bloomed, "bloom adds its colored mask over far geometry");
    pixel(image, 118, 10, red, "later HUD colors cover the bloom");

    std::vector<uint8_t> savedBloom;
    require(backend->captureState(savedBloom, error), "capture bloom history");
    native_renderer::detail::HistoryState history;
    require(native_renderer::detail::decodeHistoryState(savedBloom, history, error), "decode GPH1 bloom history");
    const bool legacy = std::getenv("SOTC_BLOOM_OLD") != nullptr;
    require(history.bloom == legacy && history.gsBloom != legacy, "save state records the selected bloom history");

    backend->beginFrame();
    draw(*backend, bloomNear, 1, opaque);
    backend->holdFrame();
    backend->endFrame(128, 96);
    require(image.read(*backend) == FrameRead::Unchanged, "a held frame leaves bloom unpublished");
    drawBloom(false);
    pixel(image, 118, 58, bloomed, "a held frame preserves the temporal bloom");
    pixel(image, 10, 58, blue, "bloom history keeps its spatial mask");

    backend->beginFrame();
    draw(*backend, bloomNear, 1, opaque);
    publish(*backend, image, 128, 96);
    drawBloom(false);
    pixel(image, 118, 58, blue, "turning bloom off clears its history");

    require(backend->restoreState(savedBloom, error), "restore GPH1 bloom history");
    drawBloom(false);
    pixel(image, 118, 58, bloomed, "restored history participates in temporal bloom");
    drawBloom(false, 132);
    pixel(image, 118, 58, blue, "resizing discards history even when the GS bloom extent is unchanged");

    if (!legacy)
    {
        require(backend->restoreState(savedBloom, error), "restore GS bloom before zero-alpha frames");
        bloom.temporal = 0.0f;
        drawBloom(false);
        pixel(image, 118, 58, blue, "zero temporal alpha displays the current mask immediately");
        drawBloom(true);
        pixel(image, 118, 58, bloomed, "zero temporal alpha preserves the current frame's glow");
        require(image.pixels[(58u * image.w + 61u) * 4u + 1u] > 0,
                "zero temporal alpha still spreads the glow past the mask");
        bloom.temporal = -0.5f;
        drawBloom(false);
        pixel(image, 118, 58, blue, "negative renderer alpha also bypasses GS bloom history");
        std::vector<uint8_t> bypassed;
        native_renderer::detail::HistoryState bypassedHistory;
        require(backend->captureState(bypassed, error) &&
                native_renderer::detail::decodeHistoryState(bypassed, bypassedHistory, error) &&
                bypassedHistory.gsBloomPixels == history.gsBloomPixels, "zero temporal alpha keeps the last valid history");
        bloom.temporal = 1.0f;
        drawBloom(false);
        pixel(image, 118, 58, bloomed, "positive temporal alpha resumes the preserved history");
        bloom.temporal = 0.0f;
        drawBloom(true, 132);
        require(backend->captureState(bypassed, error) &&
                native_renderer::detail::decodeHistoryState(bypassed, bypassedHistory, error) &&
                !bypassedHistory.gsBloom, "zero temporal alpha does not create a history after resizing");
    }

    std::printf("PASS: Vulkan geometry, frame output, depth fog, depth of field, glow and %s bloom\n",
                legacy ? "legacy" : "GS");
}
