#pragma once

#include "../native_backend.h"
#include "vk_recorded_draw.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_stats.h"

#include <algorithm>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>

namespace native_renderer::detail
{
    // The EE records one frame while the worker owns the previous frame and
    // its Vulkan resources. Each frame still goes through Backend::endFrame
    // in order, so the geometry fence and presentation keep their usual roles.
    class DesktopVulkanRenderWorker final : public Backend
    {
    public:
        struct Options
        {
            uint32_t maxTextureDimension;
            std::function<Tuning()> tuning;
            std::function<bool(uint32_t)> cacheEvictionDue;
            std::function<void(const FrameCounters &)> report;
            std::function<void()> failed;
            std::function<bool()> backendFailed = {};
            void (*initializeThread)() = nullptr;
            // The frame owns both arrays until this call returns. Indices are mesh-local.
            std::function<void(uint64_t, const Vertex *, uint32_t, const uint32_t *, uint32_t)> uploadIndexedFrameMesh = {};
            // Allow one more recorded frame at the cost of up to one frame of input latency.
            bool boundedQueue = false;
            // Borrow the resolved draw list through endFrame, returning its storage to the frame.
            std::function<void(std::vector<VulkanRecordedDraw> &, uint32_t, uint32_t)> endFrameWithDraws = {};
        };

        DesktopVulkanRenderWorker(std::unique_ptr<Backend> backend, Options options)
            : m_backend(std::move(backend)), m_options(std::move(options)), m_canSkin(m_backend->canSkin()),
              m_profileProduction(productionProfileEnabled()), m_worker(&DesktopVulkanRenderWorker::run, this)
        {
        }

        ~DesktopVulkanRenderWorker() override
        {
            finishFrames();
            {
                const std::lock_guard lock(m_mutex);
                m_stopping = true;
            }
            m_work.notify_one();
            m_worker.join();
        }

        // Effect code reads this snapshot before consulting the live desktop
        // tuning. The sink keeps its timing in the worker's frame counters.
        static const Tuning *frameTuning() { return s_tuning; }
        static bool addPresentTime(uint64_t us)
        {
            if (!s_timing)
                return false;
            s_timing->presentUs += us;
            return true;
        }

        bool hasMesh(uint64_t id) override { return m_knownMeshes.count(id) != 0; }
        bool hasTexture(uint64_t id) override { return m_knownTextures.count(id) != 0; }

        void uploadMesh(uint64_t id, const Vertex *vertices, uint32_t count, bool perFrame) override
        {
            const bool valid = vertices && count && count % 3u == 0 && count <= std::vector<Vertex>{}.max_size();
            if (perFrame)
            {
                const size_t first = m_recording.usedVertices;
                if (valid)
                {
                    auto &storage = m_recording.vertices;
                    if (count <= storage.size() - first)
                        std::copy_n(vertices, count, storage.data() + first);
                    else
                    {
                        storage.resize(first);
                        storage.insert(storage.end(), vertices, vertices + count);
                    }
                    m_recording.usedVertices += count;
                }
                m_recording.frameMeshes.push_back({id, first, 0, valid ? count : 0u, 0});
                return;
            }

            StaticMesh upload{id, {}};
            if (valid)
                upload.vertices.assign(vertices, vertices + count);
            m_recording.uploads.emplace_back(std::move(upload));
            if (valid)
                m_knownMeshes.insert(id);
            else
                m_knownMeshes.erase(id);
        }

        Vertex *frameMesh(uint32_t count) override
        {
            cancelFrameMesh();
            if (!count)
                return nullptr;
            const size_t end = m_recording.usedVertices + count;
            if (end > m_recording.vertices.size())
                m_recording.vertices.resize(end);
            m_pendingVertices = count;
            return m_recording.vertices.data() + m_recording.usedVertices;
        }

        uint32_t *frameMeshIndices(uint32_t count, uint32_t &base) override
        {
            base = 0;
            if (!m_pendingVertices)
                return nullptr;
            const size_t end = m_recording.usedIndices + count;
            if (end > m_recording.indices.size())
                m_recording.indices.resize(end);
            m_pendingIndices = count;
            return count ? m_recording.indices.data() + m_recording.usedIndices : nullptr;
        }

        void commitFrameMesh(uint64_t id, uint32_t count, uint32_t indexCount) override
        {
            const bool valid = m_pendingVertices && count <= m_pendingVertices && indexCount <= m_pendingIndices;
            m_recording.frameMeshes.push_back({id, m_recording.usedVertices, m_recording.usedIndices,
                                               valid ? count : 0u, valid ? indexCount : 0u});
            if (valid)
            {
                m_recording.usedVertices += count;
                m_recording.usedIndices += indexCount;
            }
            m_pendingVertices = m_pendingIndices = 0;
        }

        void cancelFrameMesh() override
        {
            m_pendingVertices = m_pendingIndices = 0;
        }

        bool canSkin() override { return m_canSkin; }

        void uploadSkinnedMesh(uint64_t id, const SkinVertex *vertices, uint32_t count,
                               const uint32_t *indices, uint32_t indexCount) override
        {
            if (!m_canSkin || !vertices || !indices || !count || !indexCount)
                return;
            m_recording.uploads.emplace_back(SkinnedMesh{id, {vertices, vertices + count}, {indices, indices + indexCount}});
            m_knownMeshes.insert(id);
        }

        uint32_t framePalette(const float *qwords, uint32_t count) override
        {
            if (!m_canSkin || !qwords || !count || count > kSkinPaletteQwords ||
                m_recording.palettes.size() == std::numeric_limits<uint32_t>::max())
                return 0;
            const size_t at = m_recording.paletteData.size();
            m_recording.paletteData.insert(m_recording.paletteData.end(), qwords, qwords + count * 4u);
            m_recording.palettes.push_back({at, count, 0});
            return static_cast<uint32_t>(m_recording.palettes.size());
        }

        void rewriteFramePalette(uint32_t handle, const float *qwords, uint32_t count) override
        {
            if (!handle || handle > m_recording.palettes.size() || !qwords || !count)
                return;
            const auto &palette = m_recording.palettes[handle - 1u];
            if (count <= palette.count)
                std::copy_n(qwords, count * 4u, m_recording.paletteData.data() + palette.at);
        }

        void uploadTexture(uint64_t id, uint32_t width, uint32_t height, const uint8_t *rgba, uint32_t levels) override
        {
            if (!id)
                return;
            levels = std::max(1u, levels);
            const size_t bytes = rgba ? textureBytes(width, height, levels) : 0;
            Texture upload{id, width, height, levels, {}};
            if (bytes)
                upload.pixels.assign(rgba, rgba + bytes);
            m_recording.uploads.emplace_back(std::move(upload));
            if (bytes)
                m_knownTextures.insert(id);
            else
                m_knownTextures.erase(id);
        }

        void beginFrame() override
        {
            const bool held = m_recording.hold;
            m_recording.clearTransient();
            m_recording.hold = held;
            m_pendingVertices = m_pendingIndices = 0;
        }

        void draw(uint64_t mesh, const float clip[16], const DrawState &state, float nearClip = kDefaultNearClip) override
        {
            if (!clip)
                return;
            m_recording.draws.emplace_back(mesh, clip, state, nearClip);
        }

        void setFog(const Fog &fog) override { m_recording.fog = fog; }
        void setBloom(const Bloom &bloom) override { m_recording.bloom = bloom; }
        void addScreenBlur(const ScreenBlur &blur) override { m_recording.blurs.push_back(blur); }
        void setGlowComposite(const GlowComposite &glow) override { m_recording.glow = glow; }
        void setDepthOfField(const DepthOfField &dof) override { m_recording.dof = dof; }
        void holdFrame() override { m_recording.hold = true; }

        void endFrame(uint32_t width, uint32_t height) override
        {
            const Tuning tuning = m_options.tuning();
            const uint64_t profileFrame = m_profileProduction && m_nextProfileFrame <= kProfileFrameLimit ? m_nextProfileFrame : 0;
            const bool measure = tuning.frameLog || profileFrame;
            const uint64_t start = measure ? ps2_stats::nowUs() : 0;
            const uint64_t vblank = profileFrame ? ps2_stats::vblanks.load(std::memory_order_relaxed) : 0;
            const uint64_t vif1 = profileFrame ? ps2_stats::vif1Chains.load(std::memory_order_relaxed) : 0;
            std::unique_lock lock(m_mutex);
            const bool canBuffer = m_options.boundedQueue && tuning.renderThread && m_recording.uploads.empty();
            m_idle.wait(lock, [&] { return !m_ready && (!m_busy || (canBuffer && !m_nextEviction)); });
            const uint64_t previousWait = measure ? ps2_stats::nowUs() - start : 0;
            if (m_failed)
            {
                m_recording.uploads.clear();
                return;
            }

            FrameCounters timing = std::exchange(m_completed, {});
            // While busy, the worker has already checked the next frame. Never
            // query the live Vulkan frame counter concurrently with replay.
            const bool eviction = !m_busy && m_options.cacheEvictionDue && m_options.cacheEvictionDue(0);
            const bool waitCurrent = !tuning.renderThread || eviction;
            const bool waitUploads = !waitCurrent && !m_recording.uploads.empty();
            cancelFrameMesh();
            const bool buffered = m_busy;
            Frame &destination = buffered ? m_bufferedFrame : m_queuedFrame;
            std::swap(m_recording, destination);
            m_recording.clearTransient();
            m_recording.uploads.clear();
            destination.width = width;
            destination.height = height;
            destination.tuning = tuning;
            m_uploadsPending = waitUploads;
            m_ready = true;
            m_work.notify_one();
            const uint64_t handoff = measure ? ps2_stats::nowUs() : 0;
            if (profileFrame)
            {
                ++m_nextProfileFrame;
                destination.profileFrame = profileFrame;
                destination.handoffUs = handoff;
            }
            uint64_t unblocked = handoff;
            uint64_t cacheReconcileUs = 0;
            if (waitCurrent)
            {
                waitIdle(lock);
                if (profileFrame)
                    unblocked = ps2_stats::nowUs();
                if (m_failed)
                    return;
                reconcileCache(eviction);
                if (profileFrame)
                    cacheReconcileUs = ps2_stats::nowUs() - unblocked;
                const FrameCounters current = std::exchange(m_completed, {});
                timing.renderUs += current.renderUs;
                timing.presentUs += current.presentUs;
            }
            else if (waitUploads)
            {
                m_idle.wait(lock, [this] { return !m_uploadsPending; });
                if (profileFrame)
                    unblocked = ps2_stats::nowUs();
                if (m_failed)
                    return;
            }
            const bool reportFrame = tuning.frameLog && m_options.report;
            if (reportFrame)
            {
                timing.waitUs = previousWait + (waitCurrent || waitUploads ? ps2_stats::nowUs() - handoff : 0u);
                timing.submitUs = handoff - start - previousWait;
                timing.renderWorker = true;
                timing.renderThread = tuning.renderThread;
            }
            if (reportFrame || profileFrame)
                lock.unlock();
            if (reportFrame)
                m_options.report(timing);
            if (profileFrame)
            {
                std::fprintf(stderr,
                    "[vulkan-worker-handoff] frame=%" PRIu64 " time_us=%" PRIu64 " vblank=%" PRIu64 " vif1=%" PRIu64
                    " previous_wait_us=%" PRIu64 " handoff_us=%" PRIu64 " current_wait_us=%" PRIu64
                    " upload_wait_us=%" PRIu64 " cache_reconcile_us=%" PRIu64 " buffered=%u\n",
                    profileFrame, start, vblank, vif1, previousWait, handoff - start - previousWait,
                    waitCurrent ? unblocked - handoff : 0, waitUploads ? unblocked - handoff : 0,
                    cacheReconcileUs, unsigned(buffered));
            }
        }

        bool timesItself() override { return true; }

        // Vulkan readback already protects publication with FrameOutput's
        // mutex. A host read must stay independent of the EE/worker handoff.
        FrameRead readFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t *seen) override
        {
            return m_backend->readFrame(rgba, width, height, seen);
        }

        void finishFrames() override
        {
            std::unique_lock lock(m_mutex);
            waitIdle(lock);
            m_backend->finishFrames();
        }

        bool resetStateFrame() override
        {
            std::unique_lock lock(m_mutex);
            waitIdle(lock);
            if (m_failed || !m_backend->resetStateFrame())
                return false;
            m_recording.clearTransient();
            m_recording.uploads.clear();
            m_pendingVertices = m_pendingIndices = 0;
            m_knownMeshes.clear();
            m_knownTextures.clear();
            m_completed = {};
            return true;
        }

        bool captureState(std::vector<uint8_t> &out, std::string &error) const override
        {
            std::unique_lock lock(m_mutex);
            waitIdle(lock);
            if (m_failed)
            {
                error = "The Vulkan render worker has stopped.";
                return false;
            }
            m_backend->finishFrames();
            return m_backend->captureState(out, error);
        }

        bool validateState(const std::vector<uint8_t> &data, std::string &error) const override
        {
            std::unique_lock lock(m_mutex);
            waitIdle(lock);
            return m_backend->validateState(data, error);
        }

        bool restoreState(const std::vector<uint8_t> &data, std::string &error) override
        {
            std::unique_lock lock(m_mutex);
            waitIdle(lock);
            if (m_failed)
            {
                error = "The Vulkan render worker has stopped.";
                return false;
            }
            m_backend->finishFrames();
            return m_backend->restoreState(data, error);
        }

    private:
        struct FrameMesh
        {
            uint64_t id;
            size_t vertexStart, indexStart;
            uint32_t count, indexCount;
        };

        struct StaticMesh
        {
            uint64_t id;
            std::vector<Vertex> vertices;
        };

        struct SkinnedMesh
        {
            uint64_t id;
            std::vector<SkinVertex> vertices;
            std::vector<uint32_t> indices;
        };

        struct Texture
        {
            uint64_t id;
            uint32_t width, height, levels;
            std::vector<uint8_t> pixels;
        };

        using Upload = std::variant<StaticMesh, SkinnedMesh, Texture>;

        struct Palette
        {
            size_t at;
            uint32_t count;
            uint32_t backendHandle;
        };

        struct Frame
        {
            std::vector<Upload> uploads;
            std::vector<FrameMesh> frameMeshes;
            // Keep scratch elements alive across frames. Only committed ranges
            // advance the cursors, so oversized reservations need no clearing.
            std::vector<Vertex> vertices;
            std::vector<uint32_t> indices;
            size_t usedVertices = 0, usedIndices = 0;
            std::vector<Palette> palettes;
            std::vector<float> paletteData;
            std::vector<VulkanRecordedDraw> draws;
            std::vector<ScreenBlur> blurs;
            Fog fog{};
            Bloom bloom{};
            GlowComposite glow{};
            DepthOfField dof{};
            Tuning tuning{};
            uint64_t profileFrame = 0, handoffUs = 0;
            uint32_t width = 0, height = 0;
            bool hold = false;

            void clearTransient()
            {
                frameMeshes.clear();
                usedVertices = usedIndices = 0;
                palettes.clear();
                paletteData.clear();
                draws.clear();
                blurs.clear();
                fog = {};
                bloom = {};
                glow = {};
                dof = {};
                hold = false;
            }
        };

        size_t textureBytes(uint32_t width, uint32_t height, uint32_t levels) const
        {
            if (!width || !height || width > m_options.maxTextureDimension || height > m_options.maxTextureDimension)
                return 0;
            uint32_t maxLevels = 1;
            for (uint32_t dimension = std::max(width, height); dimension > 1; dimension /= 2)
                ++maxLevels;
            if (levels > maxLevels)
                return 0;
            size_t bytes = 0;
            const size_t limit = std::vector<uint8_t>{}.max_size();
            for (uint32_t level = 0; level < levels; ++level)
            {
                if (size_t(width) > (limit - bytes) / 4u / height)
                    return 0;
                bytes += size_t(width) * height * 4u;
                width = std::max(1u, width / 2u);
                height = std::max(1u, height / 2u);
            }
            return bytes;
        }

        void apply(const StaticMesh &upload)
        {
            m_backend->uploadMesh(upload.id, upload.vertices.data(), static_cast<uint32_t>(upload.vertices.size()), false);
        }

        void apply(const SkinnedMesh &upload)
        {
            m_backend->uploadSkinnedMesh(upload.id, upload.vertices.data(), static_cast<uint32_t>(upload.vertices.size()),
                                         upload.indices.data(), static_cast<uint32_t>(upload.indices.size()));
        }

        void apply(const Texture &upload)
        {
            m_backend->uploadTexture(upload.id, upload.width, upload.height, upload.pixels.empty() ? nullptr : upload.pixels.data(), upload.levels);
        }

        void apply(const Frame &frame, const FrameMesh &mesh)
        {
            if (!mesh.count || !mesh.indexCount)
            {
                const auto *vertices = mesh.count ? frame.vertices.data() + mesh.vertexStart : nullptr;
                m_backend->uploadMesh(mesh.id, vertices, mesh.count, true);
                return;
            }

            if (m_options.uploadIndexedFrameMesh)
            {
                m_options.uploadIndexedFrameMesh(mesh.id, frame.vertices.data() + mesh.vertexStart, mesh.count,
                                                 frame.indices.data() + mesh.indexStart, mesh.indexCount);
                return;
            }

            Vertex *vertices = m_backend->frameMesh(mesh.count);
            if (vertices)
            {
                uint32_t base = 0;
                if (auto *indices = m_backend->frameMeshIndices(mesh.indexCount, base))
                {
                    std::copy_n(frame.vertices.data() + mesh.vertexStart, mesh.count, vertices);
                    std::transform(frame.indices.data() + mesh.indexStart, frame.indices.data() + mesh.indexStart + mesh.indexCount,
                                   indices, [base](uint32_t index) { return index + base; });
                    m_backend->commitFrameMesh(mesh.id, mesh.count, mesh.indexCount);
                    return;
                }
            }
            m_backend->cancelFrameMesh();
            m_backend->uploadMesh(mesh.id, nullptr, 0, true);
        }

        void replay(Frame &frame)
        {
            for (const auto &mesh : frame.frameMeshes)
                apply(frame, mesh);
            for (auto &palette : frame.palettes)
                palette.backendHandle = m_backend->framePalette(frame.paletteData.data() + palette.at, palette.count);
            const auto resolvePalette = [&frame](VulkanRecordedDraw &draw) {
                auto &handle = draw.state.skinPalette;
                if (!handle)
                    return true;
                if (handle > frame.palettes.size())
                    return false;
                handle = frame.palettes[handle - 1u].backendHandle;
                return handle != 0;
            };
            if (m_options.endFrameWithDraws)
            {
                // Move only draws following a rejected palette, preserving
                // the original order within each display layer.
                auto kept = frame.draws.begin();
                for (auto it = kept; it != frame.draws.end(); ++it)
                {
                    if (!resolvePalette(*it))
                        continue;
                    if (kept != it)
                        *kept = std::move(*it);
                    ++kept;
                }
                frame.draws.erase(kept, frame.draws.end());
            }
            else
            {
                for (auto &draw : frame.draws)
                    if (resolvePalette(draw))
                        m_backend->draw(draw.mesh, draw.clip, draw.state, draw.nearClip);
            }
            m_backend->setFog(frame.fog);
            m_backend->setBloom(frame.bloom);
            for (const auto &blur : frame.blurs)
                m_backend->addScreenBlur(blur);
            m_backend->setGlowComposite(frame.glow);
            m_backend->setDepthOfField(frame.dof);
            if (frame.hold)
                m_backend->holdFrame();
        }

        void reconcileCache(bool eviction)
        {
            if (eviction)
            {
                std::erase_if(m_knownMeshes, [this](uint64_t id) { return !m_backend->hasMesh(id); });
                std::erase_if(m_knownTextures, [this](uint64_t id) { return !m_backend->hasTexture(id); });
            }
            for (const auto &upload : m_queuedFrame.uploads)
            {
                std::visit([this](const auto &item) {
                    using Item = std::decay_t<decltype(item)>;
                    if constexpr (std::is_same_v<Item, Texture>)
                    {
                        if (m_backend->hasTexture(item.id))
                            m_knownTextures.insert(item.id);
                        else
                            m_knownTextures.erase(item.id);
                    }
                    else if (m_backend->hasMesh(item.id))
                        m_knownMeshes.insert(item.id);
                    else
                        m_knownMeshes.erase(item.id);
                }, upload);
            }
        }

        static bool productionProfileEnabled()
        {
            const char *profile = std::getenv("SOTC_VULKAN_PRODUCTION_PROFILE");
            return profile && std::strcmp(profile, "1") == 0;
        }

        void waitIdle(std::unique_lock<std::mutex> &lock) const
        {
            m_idle.wait(lock, [this] { return !m_ready && !m_busy; });
        }

        void run()
        {
            if (m_options.initializeThread)
                m_options.initializeThread();
            std::unique_lock lock(m_mutex);
            for (;;)
            {
                m_work.wait(lock, [this] { return m_ready || m_stopping; });
                if (m_stopping)
                    return;
                const bool confirmUploads = m_uploadsPending;
                m_ready = false;
                m_busy = true;
                if (m_options.boundedQueue)
                {
                    m_nextEviction = m_options.cacheEvictionDue && m_options.cacheEvictionDue(1);
                    m_idle.notify_all();
                }
                lock.unlock();

                FrameCounters timing{};
                Frame &frame = m_queuedFrame;
                s_tuning = &frame.tuning;
                s_timing = &timing;
                const uint64_t profileFrame = m_profileProduction ? std::exchange(frame.profileFrame, 0) : 0;
                const uint64_t start = s_tuning->frameLog || profileFrame ? ps2_stats::nowUs() : 0;
                const uint64_t scheduleUs = profileFrame ? start - frame.handoffUs : 0;
                const size_t uploadCount = profileFrame ? frame.uploads.size() : 0;
                uint64_t uploadsEnd = 0, replayStart = 0, endFrameStart = 0;
                bool failed = false;
                try
                {
                    m_backend->beginFrame();
                    for (const auto &upload : frame.uploads)
                        std::visit([this](const auto &item) { apply(item); }, upload);
                    if (profileFrame)
                        uploadsEnd = ps2_stats::nowUs();
                    failed = confirmUploads && m_options.backendFailed && m_options.backendFailed();
                    if (!failed)
                    {
                        if (confirmUploads)
                        {
                            // On frames without eviction, the cache entries are
                            // resolved before geometry and presentation.
                            const std::lock_guard cacheLock(m_mutex);
                            reconcileCache(false);
                            m_uploadsPending = false;
                            m_idle.notify_all();
                        }
                        if (profileFrame)
                            replayStart = ps2_stats::nowUs();
                        replay(frame);
                        if (profileFrame)
                            endFrameStart = ps2_stats::nowUs();
                        if (m_options.endFrameWithDraws)
                            m_options.endFrameWithDraws(frame.draws, frame.width, frame.height);
                        else
                            m_backend->endFrame(frame.width, frame.height);
                        failed = m_options.backendFailed && m_options.backendFailed();
                    }
                }
                catch (...)
                {
                    failed = true;
                    std::fputs("[vulkan] desktop render worker stopped while processing a frame\n", stderr);
                    if (m_options.failed)
                        m_options.failed();
                }
                const uint64_t end = start ? ps2_stats::nowUs() : 0;
                if (s_tuning->frameLog && start)
                    timing.renderUs = end - start - timing.presentUs;
                s_timing = nullptr;
                s_tuning = nullptr;

                lock.lock();
                // A drain can complete both the current and the buffered frame.
                m_completed.renderUs += timing.renderUs;
                m_completed.presentUs += timing.presentUs;
                if (failed)
                    m_ready = false;
                else if (m_ready)
                    std::swap(m_queuedFrame, m_bufferedFrame);
                m_failed = failed;
                m_uploadsPending = false;
                m_busy = false;
                m_idle.notify_all();
                if (profileFrame)
                {
                    lock.unlock();
                    std::fprintf(stderr,
                        "[vulkan-worker] frame=%" PRIu64 " time_us=%" PRIu64 " schedule_us=%" PRIu64
                        " uploads_us=%" PRIu64 " upload_count=%zu upload_confirm_us=%" PRIu64
                        " replay_us=%" PRIu64 " end_frame_us=%" PRIu64 " failed=%u\n",
                        profileFrame, start, scheduleUs, (uploadsEnd ? uploadsEnd : end) - start, uploadCount,
                        replayStart ? replayStart - uploadsEnd : 0,
                        replayStart ? (endFrameStart ? endFrameStart : end) - replayStart : 0,
                        endFrameStart ? end - endFrameStart : 0, unsigned(failed));
                    lock.lock();
                }
            }
        }

        inline static thread_local const Tuning *s_tuning = nullptr;
        inline static thread_local FrameCounters *s_timing = nullptr;

        std::unique_ptr<Backend> m_backend;
        const Options m_options;
        const bool m_canSkin;
        const bool m_profileProduction;
        // Vulkan geometry frames start at 1 and advance even when held.
        static constexpr uint64_t kProfileFrameLimit = 12000;
        uint64_t m_nextProfileFrame = 1;
        std::unordered_set<uint64_t> m_knownMeshes, m_knownTextures;
        Frame m_recording, m_queuedFrame, m_bufferedFrame;
        uint32_t m_pendingVertices = 0, m_pendingIndices = 0;

        mutable std::mutex m_mutex;
        mutable std::condition_variable m_idle;
        std::condition_variable m_work;
        FrameCounters m_completed{};
        bool m_nextEviction = false;
        bool m_ready = false, m_busy = false, m_uploadsPending = false, m_stopping = false, m_failed = false;
        std::thread m_worker;
    };
}
