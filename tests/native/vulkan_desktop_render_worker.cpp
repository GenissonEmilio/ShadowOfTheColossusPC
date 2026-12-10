#include "vulkan/vk_desktop_render_worker.h"

#include <atomic>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <unordered_map>

using namespace native_renderer;
using native_renderer::detail::Backend;
using native_renderer::detail::DesktopVulkanRenderWorker;
using namespace std::chrono_literals;

namespace
{
    void require(bool result, const char *message)
    {
        if (!result)
        {
            std::fprintf(stderr, "%s\n", message);
            std::exit(1);
        }
    }

    struct RecordedDraw
    {
        uint64_t mesh;
        unsigned order;
        float clip, vertex, palette;
        uint8_t texel;
        float nearClip;
    };

    struct RecordedFrame
    {
        uint32_t width;
        bool held, showSky;
        std::vector<RecordedDraw> draws;
    };

    class FakeBackend final : public Backend
    {
    public:
        bool hasMesh(uint64_t id) override { return meshes.contains(id); }
        bool hasTexture(uint64_t id) override { return textures.contains(id); }

        void uploadMesh(uint64_t id, const Vertex *vertices, uint32_t count, bool perFrame) override
        {
            auto &destination = perFrame ? frameMeshes : meshes;
            if (vertices && count)
                destination[id] = vertices[0].x;
            else
                destination.erase(id);
        }

        Vertex *frameMesh(uint32_t count) override
        {
            vertices.resize(count);
            return vertices.data();
        }

        uint32_t *frameMeshIndices(uint32_t count, uint32_t &base) override
        {
            base = 4;
            indices.resize(count);
            return indices.data();
        }

        void commitFrameMesh(uint64_t id, uint32_t, uint32_t indexCount) override
        {
            require(indexCount == 3 && indices.size() == 3 && indices[0] == 6, "frame indices must use the backend's base");
            frameMeshes[id] = vertices[indices[0] - 4].x;
        }

        bool canSkin() override { return true; }
        void uploadSkinnedMesh(uint64_t id, const SkinVertex *skin, uint32_t count, const uint32_t *index, uint32_t indexCount) override
        {
            require(count == 3 && indexCount == 3 && index[1] == 1, "worker owns the skinned mesh and its indices");
            meshes[id] = skin[0].x;
        }

        uint32_t framePalette(const float *data, uint32_t count) override
        {
            require(count == 2 && data[4] == 8.0f, "partial rewrite must preserve the rest of a palette");
            if (rejectNextPalette)
            {
                rejectNextPalette = false;
                return 0;
            }
            palettes.push_back(data[0]);
            return static_cast<uint32_t>(palettes.size()) + 40u;
        }

        void uploadTexture(uint64_t id, uint32_t, uint32_t, const uint8_t *rgba, uint32_t levels) override
        {
            if (failDuringUpload)
            {
                uploadFailed = true;
                return;
            }
            if (rgba && rgba[0] != 255)
            {
                require(levels == 1 || (levels == 2 && rgba[16] == 33), "worker owns immutable mip data");
                textures[id] = rgba[0];
            }
            else
                textures.erase(id);
        }

        void beginFrame() override
        {
            draws.clear();
            frameMeshes.clear();
            palettes.clear();
            held = false;
        }

        void draw(uint64_t id, const float clip[16], const DrawState &state, float nearClip) override
        {
            const auto frame = frameMeshes.find(id);
            const auto mesh = meshes.find(id);
            const auto texture = textures.find(state.texture);
            float palette = 0.0f;
            if (state.skinPalette)
            {
                require(state.skinPalette > 40 && state.skinPalette - 40 <= palettes.size(), "draw must use the worker's palette handle");
                palette = palettes[state.skinPalette - 41u];
            }
            draws.push_back({id, state.order, clip[0], frame != frameMeshes.end() ? frame->second : mesh != meshes.end() ? mesh->second : 0.0f,
                             palette, texture != textures.end() ? texture->second : uint8_t{0}, nearClip});
        }

        void setFog(const Fog &) override {}
        void setBloom(const Bloom &) override {}
        void addScreenBlur(const ScreenBlur &) override {}
        void setGlowComposite(const GlowComposite &) override {}
        void setDepthOfField(const DepthOfField &) override {}
        void holdFrame() override { held = true; }

        void endFrame(uint32_t width, uint32_t) override
        {
            if (width == 100)
            {
                workerEntered.set_value();
                require(releaseWorker.wait_for(5s) == std::future_status::ready, "worker was never released");
            }
            if (width == 300)
                throw std::runtime_error("injected worker failure");
            const Tuning *snapshot = DesktopVulkanRenderWorker::frameTuning();
            require(snapshot && DesktopVulkanRenderWorker::addPresentTime(0), "tuning and timing must be local to the worker");
            frames.push_back({width, held || skip, snapshot->skyImage, draws});
            if (!held && !skip)
                history = static_cast<uint8_t>(width);
            skip = false;
            if (evict)
                meshes.erase(3);
        }

        FrameRead readFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &, uint64_t *) override { return FrameRead::Missing; }
        void finishFrames() override { ++finishCalls; }

        bool resetStateFrame() override
        {
            meshes.clear();
            textures.clear();
            skip = true;
            return true;
        }

        bool captureState(std::vector<uint8_t> &state, std::string &) const override
        {
            state = {history};
            return true;
        }

        bool restoreState(const std::vector<uint8_t> &state, std::string &) override
        {
            history = state.front();
            return true;
        }

        std::vector<RecordedFrame> frames;
        std::promise<void> workerEntered;
        std::shared_future<void> releaseWorker;
        unsigned finishCalls = 0;
        bool evict = false, failDuringUpload = false, uploadFailed = false;
        bool rejectNextPalette = false;

    private:
        std::unordered_map<uint64_t, float> meshes, frameMeshes;
        std::unordered_map<uint64_t, uint8_t> textures;
        std::vector<Vertex> vertices;
        std::vector<uint32_t> indices;
        std::vector<RecordedDraw> draws;
        std::vector<float> palettes;
        uint8_t history = 0;
        bool held = false, skip = false;
    };
}

int main()
{
    auto backend = std::make_unique<FakeBackend>();
    auto *fake = backend.get();
    std::promise<void> release;
    fake->releaseWorker = release.get_future().share();
    auto entered = fake->workerEntered.get_future();
    std::promise<void> secondHandoff;
    auto secondHandoffEntered = secondHandoff.get_future();
    bool signalSecondHandoff = false;
    Tuning options;
    options.renderThread = true;
    options.frameLog = true;
    unsigned reports = 0;
    std::atomic<bool> failed{false};
    DesktopVulkanRenderWorker worker(std::move(backend), {16, [&] {
        if (std::exchange(signalSecondHandoff, false))
            secondHandoff.set_value();
        return options;
    }, [&](uint32_t) { return fake->evict; },
        [&](const FrameCounters &timing) {
            require(timing.renderWorker && timing.renderThread == options.renderThread, "report identifies worker and wait mode");
            require(DesktopVulkanRenderWorker::frameTuning() == nullptr && !DesktopVulkanRenderWorker::addPresentTime(0),
                    "the EE must receive timing outside the worker context");
            ++reports;
        }, [&] { failed.store(true); }});

    // Static uploads arrive before beginFrame and survive a held submission.
    SkinVertex skin[3]{};
    skin[0].x = 6.0f;
    uint32_t skinIndices[] = {0, 1, 2};
    worker.uploadSkinnedMesh(3, skin, 3, skinIndices, 3);
    skin[0].x = 60.0f;
    skinIndices[1] = 0;
    uint8_t rgba[20]{17};
    rgba[16] = 33;
    worker.uploadTexture(5, 2, 2, rgba, 2);
    rgba[0] = 70;
    rgba[16] = 0;
    worker.holdFrame();
    worker.beginFrame();
    worker.endFrame(1, 1);
    require(worker.hasMesh(3) && worker.hasTexture(5), "held frame uploads become available");

    float clip[16]{2.0f};
    DrawState state{};
    state.order = 8;
    state.texture = 5;
    worker.beginFrame();
    Vertex *v = worker.frameMesh(3);
    v[2].x = 9.0f;
    uint32_t base = 99;
    uint32_t *index = worker.frameMeshIndices(3, base);
    require(base == 0, "the EE writes local indices");
    index[0] = 2;
    index[1] = 1;
    index[2] = 0;
    worker.commitFrameMesh(8, 3, 3);
    worker.draw(8, clip, state, 25.0f);

    float palette[8]{3.0f, 0, 0, 0, 8.0f};
    state.skinPalette = worker.framePalette(palette, 2);
    state.skinPaletteCount = 2;
    worker.draw(3, clip, state);
    palette[0] = 4.0f;
    worker.rewriteFramePalette(state.skinPalette, palette, 1);
    palette[0] = 50.0f;
    clip[0] = 90.0f;
    worker.uploadTexture(6, 1, 1, rgba, 1);
    rgba[0] = 255;
    worker.uploadTexture(7, 1, 1, rgba, 1);
    require(worker.hasTexture(7), "a recorded upload is visible in its own frame");
    auto firstSubmitted = std::async(std::launch::async, [&] { worker.endFrame(100, 1); });
    require(entered.wait_for(5s) == std::future_status::ready, "the worker reached presentation with uploads");
    require(firstSubmitted.wait_for(1s) == std::future_status::ready,
            "the EE can record while an upload frame is still being presented");
    firstSubmitted.get();
    require(worker.hasTexture(6) && !worker.hasTexture(7), "upload results are confirmed before the next frame");

    // B records while the worker is gated on A. The next handoff has to wait.
    options.skyImage = false;
    worker.beginFrame();
    Vertex replacement[3]{};
    replacement[0].x = 12.0f;
    worker.uploadMesh(8, replacement, 3, true);
    replacement[0].x = 120.0f;
    state.skinPalette = 0;
    state.skinPaletteCount = 0;
    worker.draw(8, clip, state);
    signalSecondHandoff = true;
    auto submitted = std::async(std::launch::async, [&] { worker.endFrame(101, 1); });
    require(secondHandoffEntered.wait_for(5s) == std::future_status::ready, "B entered endFrame");
    require(submitted.wait_for(30ms) == std::future_status::timeout, "B must wait for A before handing off");
    release.set_value();
    require(submitted.wait_for(5s) == std::future_status::ready, "B handoff resumed after A");
    submitted.get();
    worker.finishFrames();
    require(fake->frames.size() == 3 && fake->frames[0].held && fake->frames[1].showSky && !fake->frames[2].showSky,
            "hold and tuning snapshots stay in frame order");
    const auto &a = fake->frames[1].draws;
    const auto &b = fake->frames[2].draws;
    require(a.size() == 2 && a[0].mesh == 8 && a[0].vertex == 9.0f && a[0].clip == 2.0f && a[0].texel == 17 &&
            a[1].mesh == 3 && a[0].order == a[1].order && a[1].vertex == 6.0f && a[1].palette == 4.0f,
            "A keeps draw order, indexed geometry, copied inputs and the rewritten GPU palette");
    require(a[0].nearClip == 25.0f && a[1].nearClip == native_renderer::detail::kDefaultNearClip,
            "replay preserves each draw's near plane");
    require(b.size() == 1 && b[0].mesh == 8 && b[0].vertex == 12.0f && b[0].clip == 90.0f,
            "B owns the reused dynamic mesh ID");

    rgba[0] = 255;
    worker.uploadTexture(5, 1, 1, rgba, 1);
    fake->evict = true;
    worker.endFrame(102, 1);
    require(!worker.hasMesh(3) && !worker.hasTexture(5), "eviction and failed upload repair the EE's cache before returning");

    std::vector<uint8_t> saved, current;
    std::string error;
    require(worker.captureState(saved, error) && saved == std::vector<uint8_t>{102} && fake->finishCalls > 1,
            "capture drains the worker and the backend before reading history");
    worker.beginFrame();
    rgba[0] = 5;
    worker.uploadTexture(17, 1, 1, rgba, 1);
    worker.draw(8, clip, state);
    require(worker.resetStateFrame() && worker.restoreState(saved, error), "reset and restore run after submitted frames");
    options.renderThread = false;
    worker.endFrame(103, 1);
    require(worker.captureState(current, error) && current == saved && fake->frames.back().draws.empty() && !worker.hasTexture(17),
            "restore suppresses the partial frame and removes pending uploads");
    require(reports == 5, "each completed handoff reports its EE timings");

    worker.endFrame(300, 1);
    require(failed.load() && !worker.captureState(current, error), "worker failures wake the EE and block invalid captures");

    // The direct path must borrow the recorded slices, even while the EE is
    // filling a different frame. The earlier indexed draw covers the fallback
    // for backends that need their own index base.
    {
        Tuning directTuning;
        directTuning.renderThread = true;
        auto directBackend = std::make_unique<FakeBackend>();
        auto *view = directBackend.get();
        std::promise<void> reading, resume;
        auto mayRead = resume.get_future();
        const Vertex *lastVertices = nullptr;
        const uint32_t *lastIndices = nullptr;
        unsigned calls = 0;
        DesktopVulkanRenderWorker::Options directOptions{16, [&] { return directTuning; }, {}, {}, {}};
        directOptions.uploadIndexedFrameMesh = [&](uint64_t id, const Vertex *vertices, uint32_t count,
                                                   const uint32_t *indices, uint32_t indexCount) {
            require(id == 20 + calls && count == 3 && indexCount == 3, "only committed indexed meshes use the direct path");
            if (++calls == 1)
            {
                reading.set_value();
                require(mayRead.wait_for(5s) == std::future_status::ready, "the EE must release the indexed upload");
            }
            else
                require(vertices == lastVertices && indices == lastIndices, "the worker borrows the original arrays");
            require(indices[0] == 2 && indices[1] == 1 && indices[2] == 0 && vertices[2].x == float(id),
                    "each indexed slice has its own vertices and mesh-local indices");
        };
        DesktopVulkanRenderWorker direct(std::move(directBackend), std::move(directOptions));
        direct.beginFrame();
        for (uint64_t id : {20u, 21u})
        {
            Vertex *vertices = direct.frameMesh(4);
            vertices[2].x = float(id);
            uint32_t *indices = direct.frameMeshIndices(6, base);
            indices[0] = 2;
            indices[1] = 1;
            indices[2] = 0;
            lastVertices = vertices;
            lastIndices = indices;
            direct.commitFrameMesh(id, 3, 3);
        }
        direct.endFrame(110, 1);
        require(reading.get_future().wait_for(5s) == std::future_status::ready, "worker started the direct upload");
        direct.beginFrame();
        direct.frameMesh(4)[2].x = 99.0f;
        direct.frameMeshIndices(6, base)[0] = 0;
        direct.cancelFrameMesh();
        direct.uploadMesh(8, replacement, 3, true);
        direct.draw(8, clip, state);
        resume.set_value();
        direct.endFrame(111, 1);
        direct.finishFrames();
        require(calls == 2 && view->frames.size() == 2 && view->frames[1].draws.size() == 1 &&
                    view->frames[1].draws[0].vertex == replacement[0].x,
                "cancelled geometry is discarded and unindexed geometry still uses the regular upload");
    }

    // A transferred list replaces individual draw calls, including empty
    // frames. Exercise both unknown handles and a backend palette rejection.
    {
        Tuning sync{};
        sync.renderThread = false;
        auto receiver = std::make_unique<FakeBackend>();
        auto *view = receiver.get();
        view->rejectNextPalette = true;
        bool stopped = false;
        DesktopVulkanRenderWorker::Options transfer{16, [&] { return sync; }, {}, {}, [&] { stopped = true; }};
        using Draw = native_renderer::detail::VulkanRecordedDraw;
        const Draw *storage = nullptr;
        transfer.endFrameWithDraws = [&](std::vector<Draw> &draws, uint32_t width, uint32_t height) {
            if (width == 120)
            {
                require(draws.size() == 3 && draws[0].mesh == 1 && draws[1].mesh == 3 && draws[2].mesh == 5 &&
                        draws[1].state.skinPalette == 41 && draws[1].clip[0] == 90.0f && draws[1].nearClip == 30.0f,
                        "transfer preserves order, matrix, near plane and remapped palette across rejected draws");
                storage = draws.data();
            }
            else if (width == 122)
                require(draws.size() == 1 && draws.data() == storage, "the original frame reuses its draw allocation");
            else
                require(draws.empty(), "empty frames also use the transfer callback");
            view->endFrame(width, height);
        };
        DesktopVulkanRenderWorker batch(std::move(receiver), std::move(transfer));
        batch.beginFrame();
        const auto rejected = batch.framePalette(palette, 2);
        const auto valid = batch.framePalette(palette, 2);
        DrawState item{};
        for (uint32_t id = 1; id <= 5; ++id)
        {
            item.skinPalette = id == 2 ? rejected : id == 3 ? valid : id == 4 ? 99u : 0u;
            batch.draw(id, clip, item, static_cast<float>(id) * 10.0f);
        }
        batch.endFrame(120, 1);
        batch.beginFrame();
        batch.endFrame(121, 1);
        batch.beginFrame();
        batch.draw(6, clip, item);
        batch.endFrame(122, 1);
        require(view->frames.size() == 3 && view->frames.front().draws.empty(), "transfer skips per-draw replay");
        batch.beginFrame();
        batch.endFrame(300, 1);
        require(stopped && !batch.captureState(current, error), "transfer failure wakes the waiting producer");
    }

    // Block A at presentation. Only an asynchronous, upload-free B can
    // return before A completes, and the EE must wait before submitting C.
    enum class Gate { Full, Upload, Eviction, Synchronous, Failure };
    for (Gate gate : {Gate::Full, Gate::Upload, Gate::Eviction, Gate::Synchronous, Gate::Failure})
    {
        auto queuedBackend = std::make_unique<FakeBackend>();
        auto *view = queuedBackend.get();
        std::promise<void> resume, submitting;
        view->releaseWorker = resume.get_future().share();
        auto presenting = view->workerEntered.get_future();
        auto submittingNow = submitting.get_future();
        Tuning live;
        live.renderThread = true;
        live.skyImage = true;
        bool signal = false;
        DesktopVulkanRenderWorker::Options queueOptions{16, [&] {
            if (std::exchange(signal, false))
                submitting.set_value();
            return live;
        }, [&](uint32_t offset) {
            const bool due = gate == Gate::Eviction && view->frames.size() + offset == 1;
            if (!offset)
                view->evict = due;
            return due;
        }, {}, {}, [&] { return gate == Gate::Failure && !view->frames.empty(); }};
        queueOptions.boundedQueue = true;
        DesktopVulkanRenderWorker queued(std::move(queuedBackend), std::move(queueOptions));
        queued.uploadMesh(3, replacement, 3, false);
        queued.endFrame(100, 1);
        require(presenting.wait_for(5s) == std::future_status::ready, "A reached presentation in bounded mode");
        live.skyImage = false;
        live.renderThread = gate != Gate::Synchronous;
        queued.beginFrame();
        if (gate == Gate::Upload)
            queued.uploadTexture(19, 1, 1, rgba, 1);
        const bool buffered = gate == Gate::Full || gate == Gate::Failure;
        if (buffered)
        {
            queued.draw(3, clip, state);
            auto bReady = std::async(std::launch::async, [&] { queued.endFrame(101, 1); });
            require(bReady.wait_for(5s) == std::future_status::ready, "one buffered frame can return while A is blocked");
            bReady.get();
            live.skyImage = true;
            queued.beginFrame();
        }
        signal = true;
        auto blocked = std::async(std::launch::async, [&] { queued.endFrame(buffered ? 102 : 101, 1); });
        require(submittingNow.wait_for(5s) == std::future_status::ready, "EE entered a protected handoff");
        require(blocked.wait_for(30ms) == std::future_status::timeout, "full queue and cache or tuning barriers must wait");
        resume.set_value();
        require(blocked.wait_for(5s) == std::future_status::ready, "the waiting handoff resumed");
        blocked.get();
        if (gate == Gate::Failure)
        {
            require(!queued.captureState(current, error) && view->frames.size() == 1, "worker failure discards the buffered frame");
            continue;
        }
        if (gate == Gate::Upload)
            require(queued.hasTexture(19), "the EE sees confirmed uploads after backpressure");
        if (gate == Gate::Eviction)
            require(!queued.hasMesh(3), "the EE sees the next eviction before recording resumes");
        if (gate == Gate::Synchronous)
            require(view->frames.size() == 2, "disabling threading drains through the current submission");
        require(queued.captureState(current, error) && current == std::vector<uint8_t>{uint8_t(buffered ? 102 : 101)},
                "capture drains through the last accepted frame");
        require(view->frames.size() == (buffered ? 3 : 2) && view->frames[0].width == 100 &&
                view->frames[1].width == 101 && !view->frames[1].showSky, "bounded replay retains order and tuning");
        if (buffered)
            require(view->frames[1].draws.size() == 1 && view->frames[2].draws.empty() && view->frames[2].showSky,
                    "the buffered frame owns its draws while the EE records C");
    }

    auto pending = std::make_unique<FakeBackend>();
    std::promise<void> releasePending;
    pending->releaseWorker = releasePending.get_future().share();
    auto pendingEntered = pending->workerEntered.get_future();
    options.renderThread = true;
    auto closing = std::make_unique<DesktopVulkanRenderWorker>(std::move(pending), DesktopVulkanRenderWorker::Options{
        16, [&] { return options; }, {}, {}, {}});
    closing->endFrame(100, 1);
    require(pendingEntered.wait_for(5s) == std::future_status::ready, "a render is pending at shutdown");
    auto shutdown = std::async(std::launch::async, [closing = std::move(closing)]() mutable { closing.reset(); });
    require(shutdown.wait_for(30ms) == std::future_status::timeout, "shutdown must wait for the pending frame");
    releasePending.set_value();
    require(shutdown.wait_for(5s) == std::future_status::ready, "shutdown completes after the frame is released");
    shutdown.get();

    auto rejected = std::make_unique<FakeBackend>();
    auto *rejectedView = rejected.get();
    options.renderThread = false;
    DesktopVulkanRenderWorker rejectedWorker(std::move(rejected), {16, [&] { return options; }, {}, {}, {},
        [&] { return !rejectedView->frames.empty(); }});
    rejectedWorker.endFrame(123, 1);
    rejectedWorker.endFrame(124, 1);
    require(rejectedView->frames.size() == 1 && !rejectedWorker.captureState(current, error),
            "a terminal failure returned by the backend stops subsequent submissions");

    auto lost = std::make_unique<FakeBackend>();
    auto *lostView = lost.get();
    lostView->failDuringUpload = true;
    options.renderThread = true;
    DesktopVulkanRenderWorker lostWorker(std::move(lost), {16, [&] { return options; }, {}, {}, {},
        [&] { return lostView->uploadFailed; }});
    lostWorker.uploadTexture(18, 1, 1, rgba, 1);
    lostWorker.endFrame(125, 1);
    require(!lostWorker.captureState(current, error) && lostView->frames.empty(),
            "a terminal upload failure wakes the EE and stops before presentation");
    return 0;
}
