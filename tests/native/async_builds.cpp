// Textures and meshes made on the worker: what stays in the frame's own time,
// what is left out until it is ready and which frames are held for it.
#include "native_backend.h"
#include "runtime/native_tuning.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
#include <unordered_set>

namespace
{
    unsigned drawn = 0, held = 0, uploaded = 0;

    void check(bool ok, const char *message)
    {
        if (ok) return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::_Exit(1);
    }

    class FakeBackend final : public native_renderer::detail::Backend
    {
    public:
        bool hasMesh(uint64_t id) override { return ids.count(id) != 0; }
        void uploadMesh(uint64_t id, const native_renderer::Vertex *, uint32_t, bool) override { ids.insert(id); }
        bool hasTexture(uint64_t id) override { return ids.count(id) != 0; }
        void uploadTexture(uint64_t id, uint32_t, uint32_t, const uint8_t *, uint32_t) override { ids.insert(id); ++uploaded; }
        void beginFrame() override {}
        void draw(uint64_t, const float[16], const native_renderer::DrawState &, float) override { ++drawn; }
        void setFog(const native_renderer::Fog &) override {}
        void setBloom(const native_renderer::Bloom &) override {}
        void addScreenBlur(const native_renderer::ScreenBlur &) override {}
        void setGlowComposite(const native_renderer::GlowComposite &) override {}
        void setDepthOfField(const native_renderer::DepthOfField &) override {}
        void endFrame(uint32_t, uint32_t) override {}
        void holdFrame() override { ++held; }
        native_renderer::FrameRead readFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &, uint64_t *) override
        { return native_renderer::FrameRead::Missing; }

    private:
        std::unordered_set<uint64_t> ids;
    };

    void frame(uint64_t mesh, uint64_t texture, unsigned draws)
    {
        native_renderer::frameCounters() = {};
        native_renderer::beginFrame();
        const float clip[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        native_renderer::DrawState state;
        for (unsigned i = 0; i < draws; ++i)
            native_renderer::draw(mesh, clip, state);
        state.texture = texture;
        native_renderer::draw(mesh, clip, state);
        native_renderer::endFrame(512, 448);
    }
}

namespace native_renderer::detail
{
    Backend *createGlBackend(std::function<void()>, bool) { return new FakeBackend; }
}

int main()
{
    using native_renderer::detail::IncompleteHold;
    // As on the Vita: more than an eighth missing, three frames at the most.
    IncompleteHold loose;
    check(!loose.hold(100, 14, false), "a few missing draws are shown when not strict");
    check(loose.hold(100, 15, false) && loose.hold(100, 15, false) && loose.hold(100, 15, false), "a scene cut is held");
    check(!loose.hold(100, 15, false), "never more than three frames in a row");
    check(loose.hold(100, 15, false), "the count starts again after a shown frame");
    // The phone: one missing draw is enough, one frame in eight.
    IncompleteHold strict;
    unsigned holds = 0;
    for (int i = 0; i < 80; ++i)
        holds += strict.hold(100, 1, true);
    check(holds == 10, "a steady stream of new things holds one frame in eight");
    check(!strict.hold(100, 0, true), "a whole frame is never held");
    IncompleteHold cut;
    check(cut.hold(10, 90, true) && cut.hold(10, 90, true) && cut.hold(10, 90, true) && !cut.hold(10, 90, true),
          "a scene cut on the phone is held three frames");

    native_renderer::setGlContext([] {}, false);
    auto &tuning = native_renderer::tuning();
    tuning.asyncBuilds = false;
    tuning.asyncInlineKb = 0.0f;
    check(native_renderer::buildInline(1ull << 40), "without the worker everything is made at once");
    check(!native_renderer::buildAsync({1}, [] {}, [] {}), "the worker is off");

    tuning.asyncBuilds = true;
    tuning.holdIncomplete = true;
    check(!native_renderer::buildInline(1), "without a budget everything goes to the worker");
    tuning.asyncInlineKb = 1.0f;
    native_renderer::beginFrame();
    check(native_renderer::buildInline(600) && !native_renderer::buildInline(600) && native_renderer::buildInline(424),
          "the frame's budget is spent once");
    check(!native_renderer::buildInline(1), "nothing is left of it");
    check(!native_renderer::buildInline(~0ull), "a huge build does not wrap around");
    native_renderer::beginFrame();
    check(native_renderer::buildInline(1024), "the next frame has a budget of its own");

    const native_renderer::Vertex vertex{};
    native_renderer::uploadMesh(7, &vertex, 1);
    std::atomic<bool> release{false}, made{false};
    const uint8_t pixel[4]{};
    check(native_renderer::buildAsync({9}, [&] { while (!release) std::this_thread::yield(); made = true; },
                                      [&] { native_renderer::uploadTexture(9, 1, 1, pixel); }), "the worker takes the texture");
    check(native_renderer::hasTexture(9) && uploaded == 0, "a texture on its way is not asked for twice");
    frame(7, 9, 99);
    check(drawn == 99 && held == 1, "the draw is left out and its frame is held");
    frame(7, 9, 99);
    check(drawn == 198 && held == 1, "the next frame is shown all the same");
    release = true;
    while (!made) std::this_thread::yield();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!uploaded && std::chrono::steady_clock::now() < deadline)
        native_renderer::beginFrame();
    drawn = 0;
    frame(7, 9, 99);
    check(uploaded == 1 && drawn == 100 && held == 1, "once made it is drawn and nothing is held");

    // A phone out of memory: the build fails, the worker and the game go on.
    bool finished = false;
    check(native_renderer::buildAsync({11}, [] { throw std::bad_alloc(); }, [&] { finished = true; }), "the worker takes it");
    while (!finished && std::chrono::steady_clock::now() < deadline)
        native_renderer::beginFrame();
    check(finished && !native_renderer::hasTexture(11), "a build without memory is asked for again");
    std::puts("PASS: worker builds, inline budget and held frames");
    std::fflush(nullptr);
    std::_Exit(0); // the worker runs to the end of the process
}
