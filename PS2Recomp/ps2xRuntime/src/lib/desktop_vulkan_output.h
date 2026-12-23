#pragma once

#include "desktop_benchmark.h"
#include "native/vulkan/vk_backend.h"
#include "native/vulkan/vk_desktop_render_worker.h"
#include "native/vulkan/vk_presenter.h"
#include "native/vulkan/vk_surface_desktop.h"
#include "runtime/native_tuning.h"
#include "raylib.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace desktop_input
{
    void pollVulkan(bool menuBlocked, GLFWwindow *presentationWindow);
}

namespace native_renderer::vulkan
{
    // The GLFW window is only used on the host thread. The guest thread owns
    // the Vulkan queue after initialization, including the presentation calls.
    class DesktopVulkanOutput
    {
    public:
        bool initialize(int width, int height, const char *title, bool hidden, bool diagnostic,
                        bool vsync, std::string &error)
        {
            hidden_ = hidden;
            diagnostic_ = diagnostic;
            hostWindow_ = glfwGetCurrentContext();
            state_->vsync.store(vsync, std::memory_order_relaxed);
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
            const std::string outputTitle = diagnostic ? std::string(title) + " (Vulkan output)" : title;
            const bool created = surface_.initialize(width, height, outputTitle.c_str(), error);
            glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_TRUE);
            glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
            ContextOptions options;
            if (!created || !surface_.contextOptions(options, error))
                return false;

            auto sink = std::make_unique<Sink>(*state_);
            std::unique_ptr<detail::Backend> backend(detail::createVulkanBackend(options, std::move(sink), error));
            if (!backend)
                return false;

            if (!detail::adoptVulkanBackend(std::move(backend),
                    [state = state_] { return !state->failed.load(std::memory_order_acquire); },
                    [state = state_] { return state->frameReady.load(std::memory_order_acquire); }))
            {
                error = "The native renderer was already initialized";
                return false;
            }
            if (!hidden_ && !diagnostic_ && hostWindow_)
            {
                auto *window = surface_.window();
                const auto key = glfwSetKeyCallback(hostWindow_, nullptr);
                glfwSetKeyCallback(hostWindow_, key);
                glfwSetKeyCallback(window, key);
                const auto button = glfwSetMouseButtonCallback(hostWindow_, nullptr);
                glfwSetMouseButtonCallback(hostWindow_, button);
                glfwSetMouseButtonCallback(window, button);
                const auto cursor = glfwSetCursorPosCallback(hostWindow_, nullptr);
                glfwSetCursorPosCallback(hostWindow_, cursor);
                glfwSetCursorPosCallback(window, cursor);
                const auto scroll = glfwSetScrollCallback(hostWindow_, nullptr);
                glfwSetScrollCallback(hostWindow_, scroll);
                glfwSetScrollCallback(window, scroll);
            }
            return true;
        }

        void setFullscreen(bool enabled)
        {
            if (hidden_ || diagnostic_ || !hostWindow_)
                return;

            auto *window = surface_.window();
            if (enabled && !surface_.fullscreen())
            {
                // The active window owns the last windowed position and size.
                // Enter on both windows on that monitor, including when F11
                // was pressed with the Vulkan window focused.
                if (visible_)
                    copyWindowBounds(window, hostWindow_);
                else
                    copyWindowBounds(hostWindow_, window);
            }
            const bool leaving = !enabled && surface_.fullscreen();
            surface_.setFullscreen(enabled);
            if (leaving && !glfwGetWindowAttrib(hostWindow_, GLFW_MAXIMIZED) &&
                !glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
            {
                // The host's window resolution may have been changed in the
                // video menu while fullscreen was active.
                int width, height;
                glfwGetWindowSize(hostWindow_, &width, &height);
                glfwSetWindowSize(window, width, height);
            }
        }

        bool update(bool enabled, float aspectRatio, bool vsync)
        {
            const bool active = enabled && state_->frameReady.load(std::memory_order_acquire) &&
                                !state_->failed.load(std::memory_order_acquire);
            const bool visible = active && !hidden_;
            auto *window = surface_.window();
            if (visible_ != visible)
            {
                const bool exclusive = !diagnostic_ && hostWindow_;
                const bool focus = exclusive && glfwGetWindowAttrib(visible ? hostWindow_ : window, GLFW_FOCUSED);
                if (exclusive && !surface_.fullscreen())
                {
                    auto *from = visible ? hostWindow_ : window;
                    auto *to = visible ? window : hostWindow_;
                    copyWindowBounds(from, to);
                }
                if (visible)
                {
                    glfwShowWindow(window);
                    if (exclusive) SetWindowState(FLAG_WINDOW_HIDDEN);
                }
                else
                {
                    if (exclusive) ClearWindowState(FLAG_WINDOW_HIDDEN);
                    glfwHideWindow(window);
                }
                if (focus) glfwFocusWindow(visible ? window : hostWindow_);
                visible_ = visible;
            }

            const VkExtent2D extent = active ? surface_.framebufferExtent() : VkExtent2D{};
            state_->vsync.store(vsync, std::memory_order_relaxed);
            state_->aspectRatio.store(aspectRatio, std::memory_order_relaxed);
            state_->extent.store((uint64_t{extent.width} << 32) | extent.height, std::memory_order_release);
            if (!extent.width || !extent.height)
            {
                lastInactiveFrame_ = presented();
                return false;
            }
            return presented() != lastInactiveFrame_;
        }

        bool closeRequested() const { return glfwWindowShouldClose(surface_.window()) != GLFW_FALSE; }
        GLFWwindow *inputWindow() const { return visible_ && !diagnostic_ ? surface_.window() : nullptr; }
        VkExtent2D framebufferExtent() const { return surface_.framebufferExtent(); }
        uint64_t presented() const { return state_->presented.load(std::memory_order_acquire); }

    private:
        static void copyWindowBounds(GLFWwindow *from, GLFWwindow *to)
        {
            if (glfwGetWindowMonitor(from) || glfwGetWindowMonitor(to))
                return;
            if (DesktopSurface::supportsWindowPlacement())
            {
                int x, y;
                glfwGetWindowPos(from, &x, &y);
                glfwSetWindowPos(to, x, y);
            }
            int width, height;
            glfwGetWindowSize(from, &width, &height);
            glfwSetWindowSize(to, width, height);
        }

        struct State
        {
            std::atomic<uint64_t> extent{0};
            std::atomic<uint64_t> presented{0};
            std::atomic<float> aspectRatio{0.0f};
            std::atomic<bool> vsync{true};
            std::atomic<bool> frameReady{false};
            std::atomic<bool> failed{false};
        };

        class Sink final : public FrameSink
        {
        public:
            explicit Sink(State &state) : state_(state) {}
            ~Sink() override { presenter_.shutdown(); }

            bool initialize(Context &context, std::string &error) override
            {
                if (!presenter_.initialize(context, error))
                    return false;
                const char *option = std::getenv("SOTC_VULKAN_PACING");
                if (!option || option[0] != '1' || option[1] != '\0')
                    return true;
                return presenter_.enableDesktopPacing([this](PresentResult result, VkPresentModeKHR mode) {
                    if (result == PresentResult::Presented)
                        recordPresented(mode, false, true);
                    else if (result != PresentResult::Deferred)
                        deviceFailed();
                }, error);
            }

            bool present(const GeometryFrame &frame, std::string &error) override
            {
                state_.frameReady.store(true, std::memory_order_release);
                if (state_.failed.load(std::memory_order_acquire))
                {
                    error = "Vulkan desktop presentation has stopped";
                    return false;
                }
                const uint64_t size = state_.extent.load(std::memory_order_acquire);
                if (!size)
                    return true;

                const VkExtent2D extent{static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size)};
                const auto *snapshot = detail::DesktopVulkanRenderWorker::frameTuning();
                const bool logTiming = snapshot ? snapshot->frameLog : tuning().frameLog;
                const uint64_t start = logTiming ? nowUs() : 0;
                PresentImage source{frame.image, frame.format, frame.extent};
                source.frameId = frame.frameId;
                // Geometry published the image for transfer on this same queue.
                source.stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
                source.access = VK_ACCESS_TRANSFER_READ_BIT;
                source.aspectRatio = state_.aspectRatio.load(std::memory_order_relaxed);
                const bool vsync = state_.vsync.load(std::memory_order_relaxed);
                presenter_.setVsync(vsync);
                const auto result = presenter_.present(source, extent, error);
                if (logTiming)
                {
                    const uint64_t elapsed = nowUs() - start;
                    if (!detail::DesktopVulkanRenderWorker::addPresentTime(elapsed))
                        frameCounters().presentUs += elapsed;
                }
                if (result == PresentResult::Presented)
                    recordPresented(presenter_.presentMode(), vsync, false);
                if (result == PresentResult::Presented || result == PresentResult::Deferred || result == PresentResult::Queued)
                    return true;

                deviceFailed();
                return false;
            }

            bool flushPresentations() override
            {
                presenter_.flushPresentations();
                return !state_.failed.load(std::memory_order_acquire);
            }

            void deviceFailed() override
            {
                if (!state_.failed.exchange(true, std::memory_order_acq_rel))
                    std::fputs("[graphics] Vulkan direct output failed; using the compatibility GS picture\n", stderr);
            }

        private:
            void recordPresented(VkPresentModeKHR mode, bool vsync, bool paced)
            {
                const uint64_t total = state_.presented.fetch_add(1, std::memory_order_release) + 1;
                if (total == 1)
                    std::fputs("[graphics] Vulkan first frame presented\n", stderr);
                if (!modeLogged_ || lastMode_ != mode || lastVsync_ != vsync)
                {
                    modeLogged_ = true;
                    lastMode_ = mode;
                    lastVsync_ = vsync;
                    const char *modeName = mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" :
                        (mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "fifo");
                    std::fprintf(stderr, "[graphics] Vulkan vsync=%d present=%s\n", vsync, modeName);
                }
                if (paced && !pacingLogged_)
                {
                    pacingLogged_ = true;
                    std::fputs("[graphics] Vulkan paced presentation enabled\n", stderr);
                }
                trace_.record(total, total, 0, 0);
            }

            State &state_;
            Presenter presenter_;
            VkPresentModeKHR lastMode_ = VK_PRESENT_MODE_FIFO_KHR;
            bool lastVsync_ = true;
            bool modeLogged_ = false;
            bool pacingLogged_ = false;
            desktop_benchmark::Trace trace_{"vulkan"};
        };

        DesktopSurface surface_;
        std::shared_ptr<State> state_ = std::make_shared<State>();
        bool hidden_ = false;
        bool diagnostic_ = true;
        bool visible_ = false;
        GLFWwindow *hostWindow_ = nullptr;
        uint64_t lastInactiveFrame_ = 0;
    };
}
