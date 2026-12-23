// Synthetic GS packets and GPU pixels; no guest instructions or game assets.
#define GL_GLEXT_PROTOTYPES 1
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include "raylib.h"
#ifndef SOTC_NATIVE_TEST_SOURCE
#define SOTC_NATIVE_TEST_SOURCE "../../game/overrides/sotc_native.cpp"
#endif
#include SOTC_NATIVE_TEST_SOURCE
#include <array>
#include <limits>

extern const uint32_t g_ps2RecompiledFunctionTableBase = 0;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 0x10000;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 0x4000;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[0x4000] = {};

namespace {
    int failures = 0;
    void check(bool ok, const char *message) {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) ++failures;
    }
}

int main() {
    using namespace sotc_native;
    std::vector<uint8_t> ram(PS2_RAM_SIZE); g_ram = ram.data();
    auto putFloat = [&](uint32_t at, float value) { std::memcpy(ram.data() + at, &value, 4); };
    constexpr uint32_t camera = 0x1000;
    auto projection = [&](float zA, float zB) {
        g_cameraContext = camera;
        putFloat(camera + 0x4A0u + 40u, zA);
        putFloat(camera + 0x4A0u + 56u, zB);
    };

    // Independently chosen projection whose closest GS depths are nearer
    // than the native clip plane. A world fragment at w=.105 is visible.
    projection(10.0f, 100.0f);
    const float near = viewDepth(0xFFFFFFu);
    const float worldW = 0.105f;
    check(near == 0.1f, "maximum GS Z lands on the native near boundary");
    check(viewDepth(0xFFFFFFFFu) == 0.1f, "maximum XYZ2 depth also lands on the near boundary");
    check(1.0f - 0.1f / near <= 1.0f - 0.1f / worldW,
          "maximum GS Z beats a visible world fragment at w=.105");
    check(viewDepth(60u) == 2.0f, "ordinary haze depth keeps the projection inverse");
    check(viewDepth(10u) == 1e6f && viewDepth(0u) == 1e6f, "nonpositive depth denominator keeps far fallback");
    projection(0.0f, std::numeric_limits<float>::infinity());
    check(viewDepth(1u) == 1e6f, "nonfinite inverse keeps far fallback");
    projection(0.0f, 1e9f);
    check(viewDepth(1u) == 1e6f, "finite far depth remains bounded");
    g_cameraContext = 0;
    check(viewDepth(0xFFFFFFu) == 1.0f, "missing camera keeps the existing neutral fallback");
    projection(10.0f, 100.0f);

    setenv("SOTC_NATIVE_GL", "1", 1);
    SetTraceLogLevel(LOG_WARNING); SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(160, 120, "SotC GS screen-depth regression");
    if (!IsWindowReady()) return 2;
    auto *window = glfwGetCurrentContext();
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3); glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    auto *worker = glfwCreateWindow(16, 16, "depth worker", nullptr, nullptr);
    if (!worker) return 2;
    glfwMakeContextCurrent(window);
    native_renderer::setGlContext([worker] { glfwMakeContextCurrent(worker); });
    native_renderer::tuning().renderThread = false;
    native_renderer::tuning().asyncBuilds = false;
    native_renderer::tuning().midFrameRedraw = 0;
    native_renderer::tuning().hazeSource = 0;

    using V = native_renderer::Vertex;
    const V world[] = {{-1,-1,0,0,0,1,0,0,0,255,0,128}, {1,-1,0,0,0,1,1,0,0,255,0,128}, {1,1,0,0,0,1,1,1,0,255,0,128},
                       {-1,-1,0,0,0,1,0,0,0,255,0,128}, {1,1,0,0,0,1,1,1,0,255,0,128}, {-1,1,0,0,0,1,0,1,0,255,0,128}};
    native_renderer::uploadMesh(7, world, 6);
    float clip[16] = {worldW,0,0,0,0,worldW,0,0,0,0,1,0,0,0,0,worldW};
    enum class Overlay { None, ScreenCopy, ParticleDistortion, WorldEffect, OtherContext, NoTest };
    auto frame = [&](Overlay overlay) {
        native_renderer::beginFrame();
        native_renderer::DrawState state; state.order = 2; state.blend = native_renderer::Blend::Opaque;
        native_renderer::draw(7, clip, state);
        if (overlay == Overlay::ScreenCopy) {
            // Actual screen-copy assembler path: the copied green world is
            // modulated by red to black. A failed depth test leaves it green.
            g_2d = {}; g_layers = {19}; g_requested = kScreenCopy;
            feed2D(0, 0x54u); feed2D(0x42u, 0x44u);
            feed2D(1, (uint64_t{0x3F800000u} << 32) | 0x80000080u);
            auto vertex = [&](uint32_t x, uint32_t y, float u, float v) {
                uint64_t st; float uv[2] = {u,v}; std::memcpy(&st, uv, 8);
                feed2D(2, st);
                feed2D(4, uint64_t{x * 16u} | (uint64_t{y * 16u} << 16) | (uint64_t{0xFFFFFFu} << 32));
            };
            vertex(1792, 1824, 0, 0); vertex(2304, 1824, 1, 0);
            vertex(1792, 2272, 0, 1); vertex(2304, 2272, 1, 1);
            flush2D();
        } else if (overlay == Overlay::ParticleDistortion) {
            // 0x113e218's strip through the real glEnd hook. No texture request
            // precedes it: sampling anything but the screen leaves red.
            g_2d = {}; g_layers = {19}; g_requested = 0;
            constexpr uint32_t packet = 0x20000;
            uint32_t offset = packet + 0x20u;
            auto writeReg = [&](uint32_t reg, uint64_t value) {
                std::memcpy(ram.data() + offset, &value, 8);
                std::memcpy(ram.data() + offset + 8u, &reg, 4);
                offset += 16u;
            };
            writeReg(0x47u, 0x5164Au); writeReg(0x42u, 0x44u); writeReg(0, 0x5Cu);
            auto vertex = [&](uint32_t x, uint32_t y, float u, float v) {
                uint64_t st; float uv[2] = {u,v}; std::memcpy(&st, uv, 8);
                writeReg(2, st);
                writeReg(1, (uint64_t{0x3F800000u} << 32) | 0x80000080u);
                writeReg(4, uint64_t{x * 16u} | (uint64_t{y * 16u} << 16) | (uint64_t{0xFFFFFFu} << 32));
            };
            vertex(1792, 1824, 0, 0); vertex(2304, 1824, 1, 0);
            vertex(1792, 2272, 0, 1); vertex(2304, 2272, 1, 1);
            std::memcpy(ram.data() + 0x01186398u, &packet, 4);
            std::memcpy(ram.data() + 0x01186394u, &offset, 4);
            g_glEnd = [](uint8_t *, R5900Context *, PS2Runtime *) {};
            R5900Context context{};
            SET_GPR_U32(&context, 31, 0x0113E66Cu);
            glEndHook(ram.data(), &context, nullptr);
            check(g_2d.batchHeader == kScreenCopy && g_requested == 0u,
                  "particle distortion samples the screen and leaves the requested texture alone");
            flush2D();
        } else if (overlay != Overlay::None) {
            g_2d = {};
            g_requested = 0;
            uint32_t offset = 0x10000;
            const uint32_t packet = offset;
            auto writeReg = [&](uint32_t reg, uint64_t value) {
                std::memcpy(ram.data() + offset, &value, 8);
                std::memcpy(ram.data() + offset + 8u, &reg, 4);
                offset += 16u;
            };
            if (overlay != Overlay::NoTest)
                writeReg(overlay == Overlay::OtherContext ? 0x48u : 0x47u, 0x50000u);
            writeReg(0, 0x46u); // Sprite, blending enabled, GS context 1.
            writeReg(0x42u, 0x48u); // Additive light.
            writeReg(1, 0x800000FFu);
            const auto vertex = [&](uint32_t x, uint32_t y, uint32_t z) {
                writeReg(5, uint64_t{x * 16u} | (uint64_t{y * 16u} << 16) | (uint64_t{z} << 32));
            };
            vertex(1792, 1824, 0xFFFFFFu);
            vertex(2304, 2272, 60u); // Sprite Z = second vertex, w = 2 behind the wall.
            feedGlPacket(packet, offset, 25);
            flush2D();
        }
        native_renderer::endFrame(64, 64);
        std::vector<uint8_t> rgba; uint32_t width = 0, height = 0;
        if (!native_renderer::latestFrame(rgba, width, height) || width != 64 || height != 64) {
            check(false, "GPU frame readback"); return std::array<int,3>{-1,-1,-1};
        }
        const size_t pixel = (32u * 64u + 32u) * 4u;
        return std::array<int,3>{rgba[pixel],rgba[pixel+1],rgba[pixel+2]};
    };
    const auto control = frame(Overlay::None);
    check(control[0] <= 1 && control[1] >= 254 && control[2] <= 1, "GPU control: near world geometry is visible and writes depth");
    const auto corrected = frame(Overlay::ScreenCopy);
    std::printf("screen-copy pixel: RGB %d %d %d\n", corrected[0], corrected[1], corrected[2]);
    check(corrected[0] <= 1 && corrected[0] >= 0 && corrected[1] <= 1 && corrected[2] <= 1,
          "GPU: maximum-Z screen copy passes in front of near world geometry");
    const auto distortion = frame(Overlay::ParticleDistortion);
    check(distortion == corrected, "GPU: particle distortion shows the copied screen, not a flat or stale texture");
    const auto depthTested = frame(Overlay::WorldEffect);
    const auto otherContext = frame(Overlay::OtherContext);
    const auto noTest = frame(Overlay::NoTest);
    check(depthTested == control, "GPU: additive effect with TEST GEQUAL is occluded by the wall");
    check(otherContext[0] >= 254 && otherContext[1] >= 254 && otherContext[2] <= 1,
          "GPU: TEST_2 does not affect a context-1 sprite");
    check(noTest == otherContext, "GPU: a packet without TEST retains the existing overlay behavior");
    std::fflush(nullptr); std::_Exit(failures ? 1 : 0);
}
