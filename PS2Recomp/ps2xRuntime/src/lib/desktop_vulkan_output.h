#pragma once

#include "desktop_benchmark.h"
#include "native/vulkan/vk_backend.h"
#include "native/vulkan/vk_presenter.h"
#include "native/vulkan/vk_surface_desktop.h"
#include "runtime/native_tuning.h"

#include <atomic>
#include <memory>

namespace native_renderer::vulkan
{
    // The GLFW window is only used on the host thread. The guest thread owns
    // the Vulkan queue after initialization, including the presentation calls.
    class DesktopVulkanOutput
    {
    public:
        bool initialize(int width, int height, const char *title, bool hidden, std::string &error)
        {
            hidden_ = hidden;
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
            const std::string outputTitle = std::string(title) + " (Vulkan output)";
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
            return true;
        }

        bool update(bool enabled, float aspectRatio)
        {
            const bool active = enabled && state_->frameReady.load(std::memory_order_acquire) &&
                                !state_->failed.load(std::memory_order_acquire);
            const bool visible = active && !hidden_;
            auto *window = surface_.window();
            if (visible_ != visible)
            {
                if (visible)
                    glfwShowWindow(window);
                else
                    glfwHideWindow(window);
                visible_ = visible;
            }

            const VkExtent2D extent = active ? surface_.framebufferExtent() : VkExtent2D{};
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
        uint64_t presented() const { return state_->presented.load(std::memory_order_acquire); }

    private:
        struct State
        {
            std::atomic<uint64_t> extent{0};
            std::atomic<uint64_t> presented{0};
            std::atomic<float> aspectRatio{0.0f};
            std::atomic<bool> frameReady{false};
            std::atomic<bool> failed{false};
        };

        class Sink final : public FrameSink
        {
        public:
            explicit Sink(State &state) : state_(state) {}

            bool initialize(Context &context, std::string &error) override
            {
                return presenter_.initialize(context, error);
            }

            bool present(const GeometryFrame &frame, std::string &error) override
            {
                state_.frameReady.store(true, std::memory_order_release);
                const uint64_t size = state_.extent.load(std::memory_order_acquire);
                if (!size || state_.failed.load(std::memory_order_relaxed))
                    return true;

                const VkExtent2D extent{static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size)};
                const bool logTiming = tuning().frameLog;
                const uint64_t start = logTiming ? nowUs() : 0;
                PresentImage source{frame.image, frame.format, frame.extent};
                source.aspectRatio = state_.aspectRatio.load(std::memory_order_relaxed);
                const auto result = presenter_.present(source, extent, error);
                if (logTiming)
                    frameCounters().presentUs += nowUs() - start;
                if (result == PresentResult::Presented)
                {
                    const uint64_t total = state_.presented.fetch_add(1, std::memory_order_release) + 1;
                    trace_.record(total, total, 0, 0);
                }
                if (result == PresentResult::Presented || result == PresentResult::Deferred)
                    return true;

                deviceFailed();
                return false;
            }

            void deviceFailed() override
            {
                if (!state_.failed.exchange(true, std::memory_order_acq_rel))
                    std::fputs("[graphics] Vulkan direct output failed; using the compatibility GS picture\n", stderr);
            }

        private:
            State &state_;
            Presenter presenter_;
            desktop_benchmark::Trace trace_{"vulkan"};
        };

        DesktopSurface surface_;
        std::shared_ptr<State> state_ = std::make_shared<State>();
        bool hidden_ = false;
        bool visible_ = false;
        uint64_t lastInactiveFrame_ = 0;
    };
}
