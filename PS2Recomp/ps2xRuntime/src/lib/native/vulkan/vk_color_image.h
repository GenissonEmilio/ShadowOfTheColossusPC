#pragma once

#include "vk_geometry_resources.h"

namespace native_renderer::vulkan
{
    inline bool sameExtent(VkExtent2D a, VkExtent2D b)
    {
        return a.width == b.width && a.height == b.height;
    }

    struct ColorImage : Image
    {
        explicit ColorImage(const Context &context, VkExtent2D size) : Image(context), extent(size) {}

        VkResult create()
        {
            return Image::create(extent, VK_FORMAT_R8G8B8A8_UNORM, 1, VK_IMAGE_USAGE_SAMPLED_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        }

        const VkExtent2D extent;
    };

    inline VkResult ensureColorImage(const Context &context, VkExtent2D extent, std::unique_ptr<ColorImage> &image)
    {
        if (image && sameExtent(image->extent, extent))
            return VK_SUCCESS;
        auto replacement = std::make_unique<ColorImage>(context, extent);
        const VkResult result = replacement->create();
        if (result == VK_SUCCESS)
            image = std::move(replacement);
        return result;
    }

    inline void transitionColor(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
                                VkPipelineStageFlags fromStage, VkPipelineStageFlags toStage,
                                VkAccessFlags fromAccess, VkAccessFlags toAccess)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = fromAccess;
        barrier.dstAccessMask = toAccess;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, fromStage, toStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    // These images are fully overwritten. Order the transition after earlier
    // samples and transfers even when their old contents can be discarded.
    inline void discardColorForCopy(VkCommandBuffer cmd, VkImage image)
    {
        transitionColor(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT);
    }

    inline void colorCopyReadyToSample(VkCommandBuffer cmd, VkImage image)
    {
        transitionColor(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // The caller supplies colour images in the two transfer layouts.
    inline void copyColor(VkCommandBuffer cmd, VkImage source, VkExtent2D sourceExtent, const ColorImage &target)
    {
        constexpr VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (sameExtent(sourceExtent, target.extent))
        {
            VkImageCopy region{};
            region.srcSubresource = region.dstSubresource = color;
            region.extent = {sourceExtent.width, sourceExtent.height, 1};
            vkCmdCopyImage(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            return;
        }

        VkImageBlit region{};
        region.srcSubresource = region.dstSubresource = color;
        region.srcOffsets[1] = {static_cast<int32_t>(sourceExtent.width), static_cast<int32_t>(sourceExtent.height), 1};
        region.dstOffsets[1] = {static_cast<int32_t>(target.extent.width), static_cast<int32_t>(target.extent.height), 1};
        vkCmdBlitImage(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
    }
}
