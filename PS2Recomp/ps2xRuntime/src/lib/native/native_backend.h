#pragma once

// The native renderer's backends (Metal on macOS, OpenGL on macOS and the
// Vita through vitaGL): runtime/native_renderer.h picks one (native_renderer.cpp).

#include "runtime/native_renderer.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <mutex>

namespace native_renderer::detail
{
    // Backend::presentationArrival of the backend in use.
    uint64_t presentationArrival();
    // The Vulkan backend draws into its own window.
    bool vulkanActive();
    inline constexpr float kDefaultNearClip = 0.1f;
    void drawWithNearClip(uint64_t mesh, const float clip[16], const DrawState &state, float nearClip);

    inline std::array<float, 4> gsBloomBlurParameters(float size, float temporal)
    {
        // The GS blur sprites modulate their vertex alpha by the temporal
        // texture's alpha, truncating to a byte before blending the tap.
        const int alpha = static_cast<int>(std::clamp(temporal, 0.0f, 1.0f) * 128.0f + 0.5f);
        return {size, (alpha >> 1) / 128.0f, (alpha >> 2) / 128.0f, (alpha >> 3) / 128.0f};
    }

    void setInEmulator(bool emulator); // the backend's probe (native_renderer::inEmulator)

#if defined(__ANDROID__)
    struct AndroidFrameStats
    {
        uint64_t submitted = 0, handoffUs = 0;
        uint64_t rendered = 0, renderUs = 0;
        uint64_t published = 0, readbacks = 0, readbackUs = 0;
        // Producer work excludes publication and the GL pixel readback.
        uint64_t producerWorkUs = 0;
        uint64_t sharedPublishAttempts = 0, sharedPublishUs = 0;
        uint64_t sharedAcquires = 0, sharedAcquireUs = 0;
        // Host time submitting the wait and deleting its fence. The GPU waits asynchronously.
        uint64_t readyFenceSubmissions = 0, readyFenceSubmitUs = 0;
    };
    bool androidFrameStatsEnabled();
    AndroidFrameStats androidFrameStats();
#endif

    struct FrameOutput
    {
        std::mutex mutex;
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        uint64_t revision = 0;

        FrameRead read(std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h, uint64_t *seen)
        {
            const std::lock_guard lock(mutex);
            return readLocked(rgba, w, h, seen);
        }

        // Caller holds mutex when checking the shared texture and pixel buffer together.
        FrameRead readLocked(std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h, uint64_t *seen)
        {
            if (!revision)
                return FrameRead::Missing;
            w = width;
            h = height;
            if (seen && *seen == revision)
                return FrameRead::Unchanged;
            rgba = pixels;
            if (seen)
                *seen = revision;
            return FrameRead::Updated;
        }
    };

    // Which frames with draws left out are not shown (Tuning::holdIncomplete).
    class IncompleteHold
    {
    public:
        // `strict`: one missing draw is enough, though at most one frame in
        // eight goes that way (a steady stream of new things still moves).
        constexpr bool hold(uint32_t draws, uint32_t missing, bool strict)
        {
            const bool heavy = missing * 8u > draws + missing && run_ < 3u;
            const bool light = strict && missing != 0u && since_ >= 7u;
            const bool held = heavy || light;
            run_ = held ? run_ + 1u : 0u;
            since_ = held ? 0u : since_ + (since_ < 7u ? 1u : 0u);
            return held;
        }

    private:
        uint32_t run_ = 0, since_ = 7;
    };

    class Backend
    {
    public:
        virtual ~Backend() = default;
        virtual bool hasMesh(uint64_t id) = 0;
        virtual void uploadMesh(uint64_t id, const Vertex *vertices, uint32_t count, bool perFrame) = 0;
        // native_renderer::frameMesh: by default a scratch buffer handed to
        // uploadMesh at the commit (the GL backend writes into its frame arena).
        virtual Vertex *frameMesh(uint32_t count)
        {
            if (m_frameScratch.size() < count)
                m_frameScratch.resize(count);
            return m_frameScratch.data();
        }
        virtual uint32_t *frameMeshIndices(uint32_t count, uint32_t &base)
        {
            base = 0;
            if (m_indexScratch.size() < count)
                m_indexScratch.resize(count);
            return m_indexScratch.data();
        }
        virtual void commitFrameMesh(uint64_t id, uint32_t count, uint32_t indexCount)
        {
            if (!indexCount)
            {
                uploadMesh(id, m_frameScratch.data(), count, true);
                return;
            }
            m_expanded.resize(indexCount); // the triangle list
            for (uint32_t i = 0; i < indexCount; ++i)
                m_expanded[i] = m_frameScratch[m_indexScratch[i]];
            uploadMesh(id, m_expanded.data(), indexCount, true);
        }
        virtual void cancelFrameMesh() {}
        // native_renderer::gpuSkinning: none by default (the CPU poses).
        virtual bool canSkin() { return false; }
        virtual void uploadSkinnedMesh(uint64_t, const SkinVertex *, uint32_t, const uint32_t *, uint32_t) {}
        virtual uint32_t framePalette(const float *, uint32_t) { return 0; }
        // Rewrite a current recording frame's palette; no GPU skinning by default.
        virtual void rewriteFramePalette(uint32_t, const float *, uint32_t) {}
        virtual bool hasTexture(uint64_t id) = 0;
        virtual void uploadTexture(uint64_t id, uint32_t width, uint32_t height, const uint8_t *rgba, uint32_t levels) = 0;
        virtual void beginFrame() = 0;
        virtual void draw(uint64_t mesh, const float clip[16], const DrawState &state, float nearClip = kDefaultNearClip) = 0;
        virtual void setFog(const Fog &fog) = 0;
        virtual void setBloom(const Bloom &bloom) = 0;
        virtual void addScreenBlur(const ScreenBlur &blur) = 0;
        virtual void setGlowComposite(const GlowComposite &glow) = 0;
        virtual void setDepthOfField(const DepthOfField &dof) = 0;
        virtual void endFrame(uint32_t width, uint32_t height) = 0;
        // The frame ending next is not shown (its uploads still made): the
        // last one stays on screen (holdIncomplete). Backends that cannot: no-op.
        virtual void holdFrame() {}
        virtual FrameRead readFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t *seen) = 0;
        bool latestFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
        {
            return readFrame(rgba, width, height, nullptr) == FrameRead::Updated;
        }
#if defined(_WIN32) || defined(__ANDROID__) || defined(__linux__)
        virtual FrameRead readPresentationFrame(PresentationFrame &frame, std::vector<uint8_t> &rgba, uint64_t &revision, bool)
        {
            frame = {};
            return readFrame(rgba, frame.width, frame.height, &revision);
        }
        virtual void releasePresentationFrame(uint32_t) {}
        // When (nowUs) the frame read last was finished; 0: not known.
        virtual uint64_t presentationArrival() { return 0; }
        virtual bool sharedFrameReady() { return false; }
        virtual bool waitPresentationFrame(uint64_t, uint32_t) { return false; }
#endif
#if defined(__ANDROID__)
        virtual AndroidFrameStats androidFrameStats() { return {}; }
#endif
        // A backend that draws on a thread of its own: returns once every
        // frame handed over is drawn.
        virtual void finishFrames() {}
        virtual bool resetStateFrame() { return false; }
        virtual bool captureState(std::vector<uint8_t> &, std::string &error) const
        { error = "This native backend cannot capture temporal histories."; return false; }
        virtual bool validateState(const std::vector<uint8_t> &, std::string &error) const
        { error = "This native backend cannot validate temporal histories."; return false; }
        virtual bool restoreState(const std::vector<uint8_t> &, std::string &error)
        { error = "This native backend cannot restore temporal histories."; return false; }
        // It fills the frame log's render / present times itself (else the
        // front times endFrame).
        virtual bool timesItself() { return false; }

    private:
        std::vector<Vertex> m_frameScratch, m_expanded;
        std::vector<uint32_t> m_indexScratch;
    };

    // nullptr when the platform or the device does not have it.
    Backend *createMetalBackend();
    // makeCurrent: makes the OpenGL context current (on the thread that will draw).
    Backend *createGlBackend(std::function<void()> makeCurrent, bool sharePresentation);
#if defined(PS2X_HAVE_VULKAN)
    // The surface must outlive shutdownGl(). Install before starting the guest.
    bool adoptVulkanBackend(std::unique_ptr<Backend> backend, std::function<bool()> usable = {},
                            std::function<bool()> frameReady = {});
#endif
    // The host's present hook (native_renderer::setPresentHook), for the GL backend.
    const std::function<void(uint32_t, uint32_t, uint32_t)> &presentHook();
}
