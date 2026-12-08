#pragma once

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace native_renderer::vulkan
{
    class Context;

    struct PresentImage
    {
        VkImage image = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkAccessFlags access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        VkRect2D destination{};
        // An empty destination fills the swapchain image or fits this aspect ratio.
        float aspectRatio = 0.0f;
        uint64_t frameId = 0; // Optional producer ID for the presentation trace.
    };

    enum class PresentResult
    {
        Presented,
        Deferred,
        SurfaceLost,
        Failed,
        Queued,
    };

    class PresentPacer
    {
    public:
        using Clock = std::chrono::steady_clock;
        using TimePoint = Clock::time_point;

        explicit PresentPacer(bool recover = false) : recover_(recover) {}

        TimePoint deadline(TimePoint ready)
        {
            if (!active_ || ready < lastReady_)
            {
                next_ = ready + lead;
                active_ = true;
            }
            else if (ready - lastReady_ >= framePeriod * 2)
            {
                // A stalled producer has already missed a full period. Optionally
                // restart cadence at this image without adding the startup lead.
                next_ = recover_ ? ready : ready + lead;
            }
            lastReady_ = ready;
            if (next_ < ready - lead)
                next_ = ready;
            next_ = std::min(next_, ready + lead);
            const auto target = std::max(ready, next_);
            next_ += framePeriod;
            return target;
        }

        void reset() { active_ = false; }

    private:
        static constexpr auto framePeriod = std::chrono::microseconds(16667); // EE NTSC VBlank period.
        static constexpr auto lead = std::chrono::milliseconds(7);
        TimePoint lastReady_{};
        TimePoint next_{};
        bool active_ = false;
        bool recover_;
    };

    class Presenter
    {
    public:
        Presenter();
        ~Presenter();
        Presenter(const Presenter &) = delete;
        Presenter &operator=(const Presenter &) = delete;

        // The context and its surface must outlive the presenter. Calls must
        // be serialized by the caller. Queue calls require external
        // serialization unless desktop pacing is enabled.
        bool initialize(const Context &context, std::string &error);

        // Invoke the callback after an asynchronously queued frame completes.
        // The desktop caller must leave queueMutex unlocked and keep the
        // callback target alive through shutdown. The callback can run
        // on the presenting thread or inline when draining a pending frame.
        using PresentCallback = std::function<void(PresentResult, VkPresentModeKHR)>;
        bool enableDesktopPacing(PresentCallback callback, std::string &error);
        void shutdown();
        void setVsync(bool enabled);
        VkPresentModeKHR presentMode() const { return presentMode_; }

        // The source must be an 8-bit RGBA/BGRA single-sample, optimal-tiled
        // color image with TRANSFER_SRC usage. Mip and array layer zero are used.
        // Its prior and next uses must be covered by stage and access, and its
        // work must be ordered on the graphics queue. Its layout is restored.
        // A source already synchronized for transfer reads may specify transfer
        // stage/read access and TRANSFER_SRC layout to skip redundant barriers.
        // Keep it alive until the submitted copy finishes (e.g. waitIdle()).
        PresentResult present(const PresentImage &source, VkExtent2D framebufferExtent, std::string &error);
        // Submit the pending paced frame immediately and complete its callback.
        void flushPresentations() const;
        VkResult waitIdle() const;

        VkExtent2D extent() const { return extent_; }
        VkFormat format() const { return format_; }

    private:
        class Pacing;
        struct PresentStages;
        struct PreparedPresent
        {
            VkSwapchainKHR swapchain;
            VkSemaphore ready;
            uint32_t index;
            bool acquiredSuboptimal;
            PresentStages *stages;
        };

        struct Frame
        {
            VkCommandBuffer commands = VK_NULL_HANDLE;
            VkSemaphore acquired = VK_NULL_HANDLE;
            VkFence submitted = VK_NULL_HANDLE;
        };

        struct SwapchainImage
        {
            VkImage image = VK_NULL_HANDLE;
            VkSemaphore ready = VK_NULL_HANDLE;
        };

        VkResult rebuild(VkExtent2D framebufferExtent, VkFormat sourceFormat, std::string &error);
        void destroySwapchain();
        struct PresentTiming;
        PresentResult prepareAndPresent(const PresentImage &source, VkExtent2D framebufferExtent,
                                        std::string &error, PresentStages *stages);
        void writeStages() const;
        PresentResult presentPrepared(const PreparedPresent &frame, std::string *error, PresentTiming *timing = nullptr);

        std::vector<PresentStages> stages_;
        std::unique_ptr<Pacing> pacing_;
        const Context *context_ = nullptr;
        VkCommandPool commandPool_ = VK_NULL_HANDLE;
        std::array<Frame, 2> frames_{};
        std::size_t nextFrame_ = 0;
        VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
        std::vector<SwapchainImage> images_;
        VkExtent2D extent_{};
        VkExtent2D framebufferExtent_{};
        VkFormat format_ = VK_FORMAT_UNDEFINED;
        VkFormat sourceFormat_ = VK_FORMAT_UNDEFINED;
        VkFilter blitFilter_ = VK_FILTER_NEAREST;
        VkPresentModeKHR presentMode_ = VK_PRESENT_MODE_FIFO_KHR;
        bool vsync_ = true;
        bool canBlit_ = false;
        bool rebuildNeeded_ = true;
        bool suboptimal_ = false;
        VkResult terminalResult_ = VK_SUCCESS;
    };
}
