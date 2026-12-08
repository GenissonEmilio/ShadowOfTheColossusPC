#pragma once

#include <vulkan/vulkan_core.h>

#include <array>
#include <cstddef>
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
    };

    enum class PresentResult
    {
        Presented,
        Deferred,
        SurfaceLost,
        Failed,
    };

    class Presenter
    {
    public:
        Presenter() = default;
        ~Presenter();
        Presenter(const Presenter &) = delete;
        Presenter &operator=(const Presenter &) = delete;

        // The context and its surface must outlive the presenter. Calls and
        // all graphics/present queue operations require external serialization.
        bool initialize(const Context &context, std::string &error);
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
        VkResult waitIdle() const;

        VkExtent2D extent() const { return extent_; }
        VkFormat format() const { return format_; }

    private:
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
