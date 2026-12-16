// ROM-free pixel regressions for GS colour and the desktop native backdrop.
#define GL_GLEXT_PROTOTYPES 1
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include "raylib.h"
#include "runtime/native_renderer.h"
#include "runtime/native_tuning.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/native/native_backend.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
    void check(bool value,const char *message) {
        if (!value) {std::fprintf(stderr,"FAIL: %s\n",message);std::fflush(nullptr);std::_Exit(1);}
    }

    void verifyMirrorRipple(const float matrix[16]) {
        constexpr uint32_t side = 512;
        const auto uploadQuad = [](uint64_t mesh, float left, float right, uint8_t red, uint8_t green, uint8_t blue) {
            const auto vertex = [=](float x, float y) {
                return native_renderer::Vertex{x, y, 0, 0, 0, 1, 0, 0, red, green, blue, 128};
            };
            const std::array quad{vertex(left, -1), vertex(right, -1), vertex(right, 1),
                                  vertex(left, -1), vertex(right, 1), vertex(left, 1)};
            native_renderer::uploadMesh(mesh, quad.data(), quad.size());
        };
        uploadQuad(12, -1, 0, 255, 0, 0);
        uploadQuad(13, 0, 1, 0, 0, 255);
        uploadQuad(14, -1, 1, 128, 128, 128);
        auto &tuning = native_renderer::tuning();
        const float effectDetail = tuning.effectDetail;
        tuning.effectDetail = 0.0f;
        native_renderer::beginFrame();
        native_renderer::DrawState source;
        source.order = 12;
        source.reflectionSource = true;
        source.blend = native_renderer::Blend::Opaque;
        native_renderer::draw(12, matrix, source);
        native_renderer::draw(13, matrix, source);
        native_renderer::DrawState mirror;
        mirror.order = 15;
        mirror.reflectionSample = true;
        mirror.blend = native_renderer::Blend::Opaque;
        // This phase shifts band 15 to blue and leaves band 16 on red at x=253.
        mirror.mirrorRipple[0] = 2.0f;
        mirror.mirrorRipple[1] = 64.0f;
        native_renderer::draw(14, matrix, mirror);
        native_renderer::endFrame(side, side);
        tuning.effectDetail = effectDetail;

        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        check(native_renderer::latestFrame(pixels, width, height) && width == side && height == side,
              "ripple frame readback");
        const auto redAtRow = [&](uint32_t y) { return pixels[(y * side + 253u) * 4u]; };
        check(redAtRow(254) <= 1 && redAtRow(257) >= 254, "the mirror still shifts each strip");
        check(redAtRow(255) >= 63 && redAtRow(255) <= 65 &&
              redAtRow(256) >= 190 && redAtRow(256) <= 192, "the mirror filters between shifted rows at the strip seam");
    }

    void verifyScreenFade(const float matrix[16]) {
        constexpr uint32_t side = 64;
        using Vertex = native_renderer::Vertex;
        const auto quad = [](float bottom, uint8_t rgb, uint8_t topAlpha, uint8_t bottomAlpha) {
            const Vertex lowerLeft{-1, bottom, 0, 0, 0, 1, 0, 0, rgb, rgb, rgb, bottomAlpha};
            const Vertex lowerRight{1, bottom, 0, 0, 0, 1, 0, 0, rgb, rgb, rgb, bottomAlpha};
            const Vertex upperRight{1, 1, 0, 0, 0, 1, 0, 0, rgb, rgb, rgb, topAlpha};
            const Vertex upperLeft{-1, 1, 0, 0, 0, 1, 0, 0, rgb, rgb, rgb, topAlpha};
            return std::array<Vertex, 6>{lowerLeft, lowerRight, upperRight, lowerLeft, upperRight, upperLeft};
        };
        const auto background = quad(-1, 255, 128, 128);
        const auto gradient = quad(0, 0, 64, 0);
        native_renderer::uploadMesh(7, background.data(), background.size());
        native_renderer::uploadMesh(8, gradient.data(), gradient.size());
        native_renderer::DrawState draw;
        draw.screen = true;
        draw.blend = native_renderer::Blend::Opaque;
        native_renderer::beginFrame();
        native_renderer::setFog({});
        native_renderer::draw(7, matrix, draw);
        draw.order = 25;
        draw.blend = native_renderer::Blend::Normal;
        native_renderer::draw(8, matrix, draw);
        native_renderer::endFrame(side, side);

        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        check(native_renderer::latestFrame(pixels, width, height) && width == side && height == side,
              "screen fade readback");
        const auto redAtRow = [&](uint32_t y) { return pixels[(y * side + side / 2u) * 4u]; };
        check(redAtRow(31) >= 252 && redAtRow(31) <= 254, "screen fade blends below the alpha cutout");
        check(redAtRow(32) == 255, "screen fade leaves the picture past the gradient unchanged");

        native_renderer::Fog fog;
        fog.clearColour[0] = 230.0f / 255.0f;
        fog.clearColour[1] = 235.0f / 255.0f;
        fog.clearColour[2] = 200.0f / 255.0f;
        native_renderer::beginFrame();
        native_renderer::setFog(fog);
        native_renderer::draw(8, matrix, draw);
        native_renderer::endFrame(side, side);
        check(native_renderer::latestFrame(pixels, width, height), "scene clear readback");
        const auto clearPixel = pixels.data() + (32u * side + side / 2u) * 4u;
        check(clearPixel[0] == 230 && clearPixel[1] == 235 && clearPixel[2] == 200,
              "the guest clear colour is present when distance fog is disabled");
    }

    void verifyBackdrop(const float nearMatrix[16]) {
        constexpr uint32_t side = 512;
        using Vertex = native_renderer::Vertex;
        using RGB = std::array<uint8_t, 3>;
        constexpr RGB red{255, 0, 0}, blue{0, 0, 255}, green{0, 255, 0}, cyan{0, 255, 255};

        auto appendQuad = [](std::vector<Vertex> &mesh, float left, float right, const RGB &rgb, uint8_t alpha) {
            const Vertex lowerLeft{left, -1, 0, 0, 0, 1, 0, 0, rgb[0], rgb[1], rgb[2], alpha};
            const Vertex lowerRight{right, -1, 0, 0, 0, 1, 0, 0, rgb[0], rgb[1], rgb[2], alpha};
            const Vertex upperRight{right, 1, 0, 0, 0, 1, 0, 0, rgb[0], rgb[1], rgb[2], alpha};
            const Vertex upperLeft{left, 1, 0, 0, 0, 1, 0, 0, rgb[0], rgb[1], rgb[2], alpha};
            mesh.insert(mesh.end(), {lowerLeft, lowerRight, upperRight, lowerLeft, upperRight, upperLeft});
        };
        std::vector<Vertex> stripes, nearPatch, farPatch, clouds;
        stripes.reserve(6u * side);
        for (uint32_t x = 0; x < side; ++x) {
            const float left = -1.0f + 2.0f * x / side;
            appendQuad(stripes, left, left + 2.0f / side, (x & 1u) == 0u ? red : blue, 64);
        }
        appendQuad(nearPatch, -0.25f, 0.25f, green, 64);
        appendQuad(farPatch, -0.25f, 0.25f, red, 128);
        appendQuad(clouds, -1.0f, 1.0f, cyan, 128);
        native_renderer::uploadMesh(3, stripes.data(), static_cast<uint32_t>(stripes.size()));
        native_renderer::uploadMesh(4, nearPatch.data(), static_cast<uint32_t>(nearPatch.size()));
        native_renderer::uploadMesh(5, farPatch.data(), static_cast<uint32_t>(farPatch.size()));
        native_renderer::uploadMesh(6, clouds.data(), static_cast<uint32_t>(clouds.size()));
        constexpr uint8_t transparentTexel[] = {128, 128, 128, 0};
        native_renderer::uploadTexture(2, 1, 1, transparentTexel);

        float backgroundMatrix[16], farMatrix[16];
        std::copy_n(nearMatrix, 16, backgroundMatrix);
        std::copy_n(nearMatrix, 16, farMatrix);
        // Keep the screen coordinates fixed and make the background closer than both patches.
        backgroundMatrix[0] = backgroundMatrix[5] = backgroundMatrix[15] = 0.5f;
        farMatrix[0] = farMatrix[5] = farMatrix[15] = 4.0f;

        auto render = [&](bool fogEnabled, int fogSteps, bool skyImage = true,
                          const native_renderer::DrawState *cloud = nullptr, float cloudNear = 0.1f,
                          bool occludedBackdrop = false) {
            native_renderer::tuning().skyImage = skyImage;
            native_renderer::beginFrame();
            native_renderer::Fog fog;
            fog.enabled = fogEnabled;
            fog.start = 2.0f;
            fog.width = 1.0f;
            fog.steps = fogSteps;
            native_renderer::setFog(fog);
            native_renderer::DrawState background;
            background.order = 1;
            background.background = true;
            background.blend = native_renderer::Blend::Opaque;
            native_renderer::draw(3, backgroundMatrix, background);
            if (occludedBackdrop)
                native_renderer::draw(6, farMatrix, background);
            if (cloud)
                native_renderer::detail::drawWithNearClip(6, backgroundMatrix, *cloud, cloudNear);
            native_renderer::DrawState foreground;
            foreground.order = 2;
            foreground.blend = native_renderer::Blend::Opaque;
            native_renderer::draw(4, nearMatrix, foreground);
            native_renderer::draw(5, farMatrix, foreground);
            native_renderer::endFrame(side, side);
            std::vector<uint8_t> pixels;
            uint32_t width = 0, height = 0;
            check(native_renderer::latestFrame(pixels, width, height) && width == side && height == side,
                  "backdrop frame readback");
            auto pixel = [&](uint32_t x) {
                const size_t offset = (side / 2u * side + x) * 4u;
                return RGB{pixels[offset], pixels[offset + 1u], pixels[offset + 2u]};
            };
            check(pixel(side / 2u) == green, "backdrop leaves foreground depth testing intact");
            const uint8_t foregroundAlpha = pixels[(side / 2u * side + side / 2u) * 4u + 3u];
            check(foregroundAlpha >= 127 && foregroundAlpha <= 129,
                  "backdrop does not mask subsequent foreground alpha writes");
            if (fogEnabled && skyImage)
                check(pixels[(side / 2u * side + 40u) * 4u + 3u] == 255,
                      "backdrop retains the opaque alpha of the original seed pass");
            return std::array<RGB, 2>{pixel(40), pixel(41)};
        };

        const std::array<RGB, 2> sharp{red, blue};
        check(render(false, 0) == sharp, "layer 1 keeps its sharp colours with fog disabled");
        check(render(false, 0, true, nullptr, 0.1f, true) == sharp,
              "layer-1 depth remains active with fog disabled");
        // Without fog slices the backdrop is visible before the distance-fog composite.
        check(render(true, 0) == sharp, "layer 1 keeps adjacent colours in the full-size backdrop");
        check(render(true, 0, true, nullptr, 0.1f, true) == sharp,
              "a farther layer-1 surface drawn later cannot cover nearer scenery");
        check(render(true, 0, false) == std::array<RGB, 2>{}, "disabling the sky image still clears the backdrop");
        const auto fogged = render(true, 2);
        check(render(true, 2, true, nullptr, 0.1f, true) == fogged,
              "the distance-fog copy preserves layer-1 depth ordering");
        for (const auto &rgb : fogged)
            check(rgb[0] >= 126 && rgb[0] <= 129 && rgb[1] == 0 && rgb[2] >= 126 && rgb[2] <= 129,
                  "fully fogged pixels still sample the reduced backdrop");

        native_renderer::DrawState cloud;
        cloud.order = 1;
        cloud.background = true;
        cloud.texture = 2;
        cloud.blend = native_renderer::Blend::Opaque;
        cloud.framebufferOnlyAlphaFail = true;
        cloud.alphaReference = 255;
        const std::array<RGB, 2> cloudColour{cyan, cyan};
        check(render(true, 0, true, &cloud) == cloudColour,
              "layer 1 retains RGB when its alpha test fails with FB_ONLY");
        check(render(false, 0, true, &cloud) == cloudColour,
              "layer 1 retains FB_ONLY colour when distance fog is disabled");
        check(render(true, 0, true, &cloud, 1.0f) == sharp,
              "the sky seed clips layer-1 geometry in front of its near plane");
        check(render(true, 2, true, &cloud, 1.0f) == fogged,
              "clipped layer-1 geometry cannot leak into the distance-fog copy");
        check(render(false, 0, true, &cloud, 1.0f) == sharp,
              "the layer-1 near plane also applies when distance fog is disabled");
        cloud.blend = native_renderer::Blend::Normal;
        check(render(true, 0, true, &cloud) == sharp,
              "layer 1 still uses source alpha for blending with FB_ONLY");
        cloud.blend = native_renderer::Blend::Opaque;
        cloud.framebufferOnlyAlphaFail = false;
        check(render(true, 0, true, &cloud) == sharp,
              "layer 1 still discards transparent cutouts");

        // Defeated-colossus shaft colours and alpha, across both kinds of terrain.
        std::vector<Vertex> beamBackdrop, beamWorld, beamMesh, lateWorld;
        appendQuad(beamBackdrop, -1.0f, 1.0f, blue, 128);
        appendQuad(beamWorld, -1.0f, -0.35f, green, 128);
        appendQuad(beamMesh, -1.0f, 1.0f, {254, 240, 203}, 32);
        appendQuad(lateWorld, 0.35f, 1.0f, green, 128);
        native_renderer::uploadMesh(10, beamBackdrop.data(), static_cast<uint32_t>(beamBackdrop.size()));
        native_renderer::uploadMesh(11, beamWorld.data(), static_cast<uint32_t>(beamWorld.size()));
        native_renderer::uploadMesh(12, beamMesh.data(), static_cast<uint32_t>(beamMesh.size()));
        native_renderer::uploadMesh(13, lateWorld.data(), static_cast<uint32_t>(lateWorld.size()));
        constexpr uint8_t beamTexel[] = {255, 255, 255, 128};
        native_renderer::uploadTexture(3, 1, 1, beamTexel);
        float lateMatrix[16];
        std::copy_n(nearMatrix, 16, lateMatrix);
        lateMatrix[0] = lateMatrix[5] = lateMatrix[15] = 8.0f;

        for (const bool suppressFog : {false, true}) {
            native_renderer::beginFrame();
            native_renderer::Fog beamFog;
            beamFog.vertexFog = true;
            beamFog.base = 0.0f;
            beamFog.colour[1] = 1.0f;
            native_renderer::setFog(beamFog);
            native_renderer::DrawState terrain;
            terrain.blend = native_renderer::Blend::Opaque;
            terrain.order = 1;
            terrain.background = true;
            native_renderer::draw(10, backgroundMatrix, terrain);
            terrain.order = 2;
            terrain.background = false;
            native_renderer::draw(11, nearMatrix, terrain);
            native_renderer::DrawState shaft;
            shaft.order = 18;
            shaft.texture = 3;
            shaft.blend = native_renderer::Blend::Additive;
            shaft.framebufferOnlyAlphaFail = true;
            shaft.alphaReference = 64;
            shaft.backgroundVertexFog = suppressFog;
            native_renderer::draw(12, farMatrix, shaft);
            terrain.order = 19;
            native_renderer::draw(13, lateMatrix, terrain);
            native_renderer::endFrame(side, side);

            std::vector<uint8_t> pixels;
            uint32_t width = 0, height = 0;
            check(native_renderer::latestFrame(pixels, width, height) && width == side && height == side,
                  "layer-18 beam frame readback");
            const auto pixel = [&](uint32_t x) {
                const uint8_t *p = pixels.data() + (side / 2u * side + x) * 4u;
                return RGB{p[0], p[1], p[2]};
            };
            check(pixel(side / 4u) == green, "the beam is occluded by nearer world terrain");
            check(pixel(side * 3u / 4u) == green, "the beam leaves depth unwritten for farther late geometry");
            const RGB visible = pixel(side / 2u);
            check(visible[1] >= 63 && visible[1] <= 65 && visible[2] == 255,
                  "the beam stays visible over terrain from the separate backdrop pass");
            check(suppressFog ? visible[0] >= 63 && visible[0] <= 65 : visible[0] == 0,
                  "layer 18 blends the beam's authored colour when FGE is off");
        }

        constexpr uint32_t wide = 1024, pillarX = 128;
        const float pillarLeft = -1.0f + 2.0f * pillarX / wide;
        std::vector<Vertex> pillar;
        appendQuad(pillar, pillarLeft, pillarLeft + 2.0f / wide, red, 128);
        native_renderer::uploadMesh(9, pillar.data(), static_cast<uint32_t>(pillar.size()));
        native_renderer::beginFrame();
        native_renderer::Fog fog;
        fog.enabled = true;
        fog.start = 2.0f;
        fog.width = 1.0f;
        fog.steps = 2;
        native_renderer::setFog(fog);
        native_renderer::DrawState background;
        background.order = 1;
        background.background = true;
        background.blend = native_renderer::Blend::Opaque;
        native_renderer::draw(9, backgroundMatrix, background);
        native_renderer::endFrame(wide, side);
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        check(native_renderer::latestFrame(pixels, width, height) && width == wide && height == side,
              "wide fog backdrop frame readback");
        // The one-pixel pillar sits outside the two source pixels read by the old center sample.
        const auto redAt = [&](uint32_t x) { return pixels[(side / 2u * wide + x) * 4u]; };
        check(redAt(pillarX + 1u) >= 50 && redAt(pillarX + 1u) <= 65 && redAt(pillarX - 8u) == 0,
              "the reduced wide fog backdrop retains thin pillar coverage");
    }
}
int main() {
#ifdef _WIN32
    check(_putenv_s("SOTC_NATIVE_GL", "1") == 0, "set native OpenGL");
#else
    check(setenv("SOTC_NATIVE_GL", "1", 1) == 0, "set native OpenGL");
#endif
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);InitWindow(160,120,"SotC GS colour regression");
    check(IsWindowReady(),"window context");auto *window=glfwGetCurrentContext();
    glfwWindowHint(GLFW_VISIBLE,GLFW_FALSE);glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,3);glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,3);
    glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    auto *worker=glfwCreateWindow(16,16,"colour worker",nullptr,nullptr);check(worker,"renderer context");
    glfwMakeContextCurrent(window);native_renderer::setGlContext([worker]{glfwMakeContextCurrent(worker);});
    native_renderer::tuning().renderThread=false;native_renderer::tuning().asyncBuilds=false;
    const float matrix[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    const uint8_t texel[]={64,32,16,128};native_renderer::uploadTexture(1,1,1,texel);
    using V=native_renderer::Vertex;
    auto frame=[&](const char *name,bool textured,uint8_t r,uint8_t g,uint8_t b,uint8_t a,std::array<int,3> expected,bool blend=false) {
        V quad[]={{-1,-1,0,0,0,1,0,0,r,g,b,a},{1,-1,0,0,0,1,1,0,r,g,b,a},{1,1,0,0,0,1,1,1,r,g,b,a},
                  {-1,-1,0,0,0,1,0,0,r,g,b,a},{1,1,0,0,0,1,1,1,r,g,b,a},{-1,1,0,0,0,1,0,1,r,g,b,a}};
        native_renderer::uploadMesh(1,quad,6);native_renderer::beginFrame();
        native_renderer::DrawState state;state.texture=textured?1:0;
        state.blend=blend?native_renderer::Blend::Normal:native_renderer::Blend::Opaque;
        native_renderer::draw(1,matrix,state);native_renderer::endFrame(64,64);
        std::vector<uint8_t> rgba;uint32_t w=0,h=0;
        check(native_renderer::latestFrame(rgba,w,h)&&w==64&&h==64,"native frame readback");
        const size_t pixel=(32u*64u+32u)*4u;bool good=true;
        for (int i=0;i<3;++i)good&=std::abs(int(rgba[pixel+i])-expected[i])<=1;
        std::printf("%s: RGB %u %u %u; expected %d %d %d\n",name,rgba[pixel],rgba[pixel+1],rgba[pixel+2],expected[0],expected[1],expected[2]);
        check(good,name);
    };
    frame("untextured midtones",false,128,64,32,128,{128,64,32});
    frame("textured modulation unchanged",true,128,64,32,128,{64,16,4});
    frame("untextured full range",false,255,128,64,128,{255,128,64});
    frame("untextured alpha unchanged",false,128,64,32,64,{64,32,16},true);

    check(native_renderer::gpuSkinning(), "OpenGL skinning program is available");
    native_renderer::SkinVertex triangle[3]{};
    triangle[0].x = -0.18f; triangle[0].y = -0.23f;
    triangle[1].x = 0.18f; triangle[1].y = -0.23f;
    triangle[2].y = 0.23f;
    for (auto &vertex : triangle) {
        vertex.r = 240;
        vertex.a = 128;
        vertex.weight[0] = 1;
    }
    const uint32_t indices[] = {0, 1, 2};
    native_renderer::uploadSkinnedMesh(2, triangle, 3, indices, 3);
    native_renderer::beginFrame();
    float movingBone[16];
    std::copy(matrix, matrix + 16, movingBone);
    movingBone[12] = -0.5f;
    native_renderer::DrawState state;
    state.blend = native_renderer::Blend::Opaque;
    state.skinPaletteCount = 4;
    state.skinPalette = native_renderer::framePalette(movingBone, 4);
    native_renderer::draw(2, matrix, state);
    const auto movingHandle = state.skinPalette;
    state.skinPalette = native_renderer::framePalette(matrix, 4);
    native_renderer::draw(2, matrix, state);

    movingBone[12] = 0.5f;
    native_renderer::rewriteFramePalette(movingHandle, movingBone, 4);
    native_renderer::endFrame(64, 64);
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    check(native_renderer::latestFrame(rgba, w, h) && w == 64 && h == 64,
          "updated skin palette frame readback");
    const auto red = [&](uint32_t x) { return rgba[(32u * w + x) * 4u]; };
    check(red(16) == 0 && red(48) >= 239, "GPU renders the pose written after draw submission");
    check(red(32) >= 239, "rewriting the palette leaves the next draw's palette intact");
    verifyMirrorRipple(matrix);
    verifyBackdrop(matrix);
    verifyScreenFade(matrix);
    std::puts("PASS: GS colour, alpha, GPU pose and backdrop cases");std::fflush(nullptr);std::_Exit(0);
}
