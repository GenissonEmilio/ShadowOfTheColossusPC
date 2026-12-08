#pragma once

#include "../native_backend.h"
#include "vk_context.h"

#include <memory>

namespace native_renderer::vulkan
{
    struct GeometryFrame
    {
        VkImage image;
        VkExtent2D extent;
        VkFormat format;
        uint64_t frameId = 0;
    };

    class FrameSink
    {
    public:
        virtual ~FrameSink() = default;
        virtual bool initialize(Context &context, std::string &error) = 0;
        // Geometry is already submitted to the graphics queue when present()
        // runs. Queue reads after it without requiring a host fence wait, and
        // restore the image to TRANSFER_SRC_OPTIMAL. The backend owns the image
        // and waits for device work before resizing it or destroying the sink.
        virtual bool present(const GeometryFrame &frame, std::string &error) = 0;
        // Submit pending host presentations and report whether the output is usable.
        virtual bool flushPresentations() { return true; }
        virtual void deviceFailed() {}
    };
}

namespace native_renderer::detail
{
    // Offscreen Vulkan geometry backend for diagnostics. Frames use the
    // top-row-first RGBA8 readback interface, with a fence per submission.
    Backend *createVulkanBackend();
    Backend *createVulkanBackend(std::string &error);
    Backend *createVulkanBackend(const vulkan::ContextOptions &options, std::unique_ptr<vulkan::FrameSink> sink,
                                 std::string &error);
}
