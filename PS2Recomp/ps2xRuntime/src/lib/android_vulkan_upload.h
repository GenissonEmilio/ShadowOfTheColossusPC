#pragma once

#include "native/vulkan/vk_geometry_resources.h"
#include "native/vulkan/vk_presenter.h"

#include <cstring>
#include <span>

namespace ps2x::android
{
    // Used only for GS/movie fallback. The caller owns both presentation and
    // queue locks. Keep the image alive through the presenter's queue work.
    class AndroidVulkanUpload
    {
        using Context = native_renderer::vulkan::Context;
        using HostBuffer = native_renderer::vulkan::HostBuffer;
        using Image = native_renderer::vulkan::Image;
        using PresentImage = native_renderer::vulkan::PresentImage;

    public:
        AndroidVulkanUpload(const Context &context) : context_(context) {}
        ~AndroidVulkanUpload()
        {
            if (fence_)
                vkDestroyFence(context_.device, fence_, nullptr);
            if (pool_)
                vkDestroyCommandPool(context_.device, pool_, nullptr);
        }

        VkResult upload(std::span<const uint8_t> rgba, VkExtent2D extent)
        {
            const uint32_t maxSize = context_.properties.limits.maxImageDimension2D;
            if (!extent.width || !extent.height || extent.width > maxSize || extent.height > maxSize ||
                rgba.size() / 4u / extent.width < extent.height)
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            const size_t bytes = static_cast<size_t>(extent.width) * extent.height * 4u;
            VkResult result = prepare(extent, bytes);
            if (result != VK_SUCCESS)
                return result;

            std::memcpy(buffer_->data, rgba.data(), bytes);
            for (size_t i = 3; i < bytes; i += 4)
                buffer_->data[i] = 255u; // The PS2 display output ignores framebuffer alpha.
            buffer_->dirty = true;
            if ((result = buffer_->flush()) != VK_SUCCESS ||
                (result = vkResetCommandPool(context_.device, pool_, 0)) != VK_SUCCESS)
                return result;

            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if ((result = vkBeginCommandBuffer(commands_, &begin)) != VK_SUCCESS)
                return result;

            const VkImageLayout previous = ready_ ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            transition(previous, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ready_ ? VK_ACCESS_TRANSFER_READ_BIT : 0,
                       VK_ACCESS_TRANSFER_WRITE_BIT, ready_ ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {extent.width, extent.height, 1};
            vkCmdCopyBufferToImage(commands_, buffer_->buffer, image_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            if ((result = vkEndCommandBuffer(commands_)) != VK_SUCCESS ||
                (result = vkResetFences(context_.device, 1, &fence_)) != VK_SUCCESS)
                return result;

            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &commands_;
            result = vkQueueSubmit(context_.graphicsQueue, 1, &submit, fence_);
            pending_ = result == VK_SUCCESS;
            ready_ = pending_;
            return result;
        }

        PresentImage image() const
        {
            return ready_ ? PresentImage{image_->image, VK_FORMAT_R8G8B8A8_UNORM, extent_} : PresentImage{};
        }

    private:
        VkResult prepare(VkExtent2D extent, size_t bytes)
        {
            if (!pool_)
            {
                VkCommandPoolCreateInfo poolInfo{};
                poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                poolInfo.queueFamilyIndex = context_.graphicsQueueFamily;
                VkResult result = vkCreateCommandPool(context_.device, &poolInfo, nullptr, &pool_);
                if (result != VK_SUCCESS)
                    return result;

                VkCommandBufferAllocateInfo allocation{};
                allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                allocation.commandPool = pool_;
                allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocation.commandBufferCount = 1;
                VkFenceCreateInfo fenceInfo{};
                fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                if ((result = vkAllocateCommandBuffers(context_.device, &allocation, &commands_)) != VK_SUCCESS ||
                    (result = vkCreateFence(context_.device, &fenceInfo, nullptr, &fence_)) != VK_SUCCESS)
                    return result;
            }

            if (image_ && extent_.width == extent.width && extent_.height == extent.height)
            {
                if (!pending_)
                    return VK_SUCCESS;
                const VkResult result = vkWaitForFences(context_.device, 1, &fence_, VK_TRUE, UINT64_MAX);
                if (result == VK_SUCCESS)
                    pending_ = false;
                return result;
            }

            if (image_)
            {
                // The old image may still be read by the swapchain copy.
                const VkResult result = vkDeviceWaitIdle(context_.device);
                if (result != VK_SUCCESS)
                    return result;
            }
            pending_ = false;
            ready_ = false;
            auto image = std::make_unique<Image>(context_);
            auto buffer = std::make_unique<HostBuffer>(context_);
            VkResult result = image->create(extent, VK_FORMAT_R8G8B8A8_UNORM, 1,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT);
            if (result != VK_SUCCESS || (result = buffer->create(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) != VK_SUCCESS)
                return result;
            extent_ = extent;
            image_ = std::move(image);
            buffer_ = std::move(buffer);
            return VK_SUCCESS;
        }

        void transition(VkImageLayout oldLayout, VkImageLayout newLayout, VkAccessFlags oldAccess,
                        VkAccessFlags newAccess, VkPipelineStageFlags oldStage)
        {
            VkImageMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = oldAccess;
            barrier.dstAccessMask = newAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image_->image;
            barrier.subresourceRange = image_->range;
            vkCmdPipelineBarrier(commands_, oldStage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &barrier);
        }

        const Context &context_;
        std::unique_ptr<Image> image_;
        std::unique_ptr<HostBuffer> buffer_;
        VkExtent2D extent_{};
        VkCommandPool pool_ = VK_NULL_HANDLE;
        VkCommandBuffer commands_ = VK_NULL_HANDLE;
        VkFence fence_ = VK_NULL_HANDLE;
        bool pending_ = false;
        bool ready_ = false;
    };
}
