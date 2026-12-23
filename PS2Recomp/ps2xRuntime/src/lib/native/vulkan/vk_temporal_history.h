#pragma once

#include "../native_history_state.h"
#include "vk_color_image.h"

#include <cstring>

namespace native_renderer::vulkan
{
    class TemporalHistory
    {
    public:
        explicit TemporalHistory(const Context &context) : m_context(context) {}

        VkResult preparePrevious(VkExtent2D extent)
        {
            if (previousView(extent))
            {
                m_pendingPrevious.reset();
                return VK_SUCCESS;
            }
            return ensureColorImage(m_context, extent, m_pendingPrevious);
        }

        VkImageView previousView(VkExtent2D extent) const
        {
            return m_previous && sameExtent(m_previous->extent, extent) ? m_previous->view : VK_NULL_HANDLE;
        }

        // Called after all draws and effects on a rendered frame. The scene is
        // in TRANSFER_SRC_OPTIMAL and may still be needed for presentation.
        void recordPrevious(VkCommandBuffer cmd, VkImage scene, VkExtent2D extent) const
        {
            const ColorImage &target = m_pendingPrevious ? *m_pendingPrevious : *m_previous;
            discardColorForCopy(cmd, target.image);
            copyColor(cmd, scene, extent, target);
            colorCopyReadyToSample(cmd, target.image);
        }

        VkImageView bloomView(VkExtent2D scene, bool gs) const
        {
            const auto &image = gs ? m_gsBloom : m_bloom;
            // GL clears both histories when the scene changes size, including
            // the fixed-size GS texture.
            return previousView(scene) && image ? image->view : VK_NULL_HANDLE;
        }

        VkResult prepareBloom(VkExtent2D scene, VkExtent2D extent, bool gs, bool writesHistory = true)
        {
            if (!writesHistory || bloomView(scene, gs))
            {
                m_pendingBloom.reset();
                return VK_SUCCESS;
            }
            return ensureColorImage(m_context, extent, m_pendingBloom);
        }

        void recordBloom(VkCommandBuffer cmd, VkImage source, VkExtent2D extent, bool gs) const
        {
            const auto &current = gs ? m_gsBloom : m_bloom;
            const auto &target = m_pendingBloom ? *m_pendingBloom : *current;
            discardColorForCopy(cmd, target.image);
            copyColor(cmd, source, extent, target);
            colorCopyReadyToSample(cmd, target.image);
        }

        // Call only after the command finishes. Held frames do not prepare,
        // record or commit, so feedback and published pixels stay unchanged.
        void commitPrevious(bool bloomEnabled = false, bool gs = false)
        {
            if (m_pendingPrevious || !bloomEnabled)
            {
                m_bloom.reset();
                m_gsBloom.reset();
            }
            if (m_pendingPrevious)
                m_previous = std::move(m_pendingPrevious);
            if (bloomEnabled && m_pendingBloom)
                (gs ? m_gsBloom : m_bloom) = std::move(m_pendingBloom);
            m_pendingBloom.reset();
        }

        bool capture(std::vector<uint8_t> &out, std::string &error) const
        {
            const auto extent = m_previous ? m_previous->extent : VkExtent2D{};
            const auto bytes = detail::historyStateBytes(extent.width, extent.height, bool(m_bloom), bool(m_gsBloom));
            if (!extent.width || !extent.height || extent.width > 8192 || extent.height > 8192 ||
                bytes > detail::HistoryStateLimit - 64u)
            {
                error = "Vulkan temporal histories are not ready or exceed the 32 MiB state budget.";
                return false;
            }

            detail::HistoryState state;
            state.width = extent.width;
            state.height = extent.height;
            state.bloom = bool(m_bloom);
            state.gsBloom = bool(m_gsBloom);
            const std::array images{
                StateImage{m_previous.get(), &state.previous},
                StateImage{m_bloom.get(), &state.bloomPixels},
                StateImage{m_gsBloom.get(), &state.gsBloomPixels},
            };
            HostBuffer staging(m_context);
            if (!check(staging.create(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT), "allocate readback buffer", error))
                return false;

            if (!runTransfer([&](VkCommandBuffer cmd) {
                forStateImages(images, [&](const StateImage &entry, const VkBufferImageCopy &region, size_t) {
                    const auto image = entry.image->image;
                    transitionColor(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.buffer, 1, &region);
                    transitionColor(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                    VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
                });
                VkBufferMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.buffer = staging.buffer;
                barrier.size = VK_WHOLE_SIZE;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                     0, nullptr, 1, &barrier, 0, nullptr);
            }, error) || !check(staging.invalidate(), "read history pixels", error))
                return false;

            forStateImages(images, [&](const StateImage &entry, const VkBufferImageCopy &region, size_t count) {
                entry.pixels->resize(count);
                flipRows(entry.pixels->data(), staging.data + region.bufferOffset, entry.image->extent);
            });
            std::vector<uint8_t> blob;
            ps2state::Writer writer(blob, error, detail::HistoryStateLimit);
            if (!detail::historyStateCodec(writer, state))
                return false;
            out.swap(blob);
            return true;
        }

        bool validate(const std::vector<uint8_t> &blob, std::string &error) const
        {
            detail::HistoryState state;
            return decode(blob, state, error);
        }

        bool restore(const std::vector<uint8_t> &blob, std::string &error)
        {
            detail::HistoryState state;
            if (!decode(blob, state, error))
                return false;

            // Allocate and upload every replacement before publishing it.
            std::unique_ptr<ColorImage> previous, bloom, gsBloom;
            if (!check(ensureColorImage(m_context, {state.width, state.height}, previous), "allocate previous frame", error) ||
                (state.bloom && !check(ensureColorImage(m_context, {std::max(state.width / 4u, 1u), std::max(state.height / 4u, 1u)}, bloom),
                                       "allocate bloom history", error)) ||
                (state.gsBloom && !check(ensureColorImage(m_context, {64, 64}, gsBloom), "allocate GS bloom history", error)))
                return false;

            const auto bytes = detail::historyStateBytes(state.width, state.height, state.bloom, state.gsBloom);
            HostBuffer staging(m_context);
            if (!check(staging.create(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT), "allocate upload buffer", error))
                return false;
            const std::array images{
                StateImage{previous.get(), &state.previous},
                StateImage{bloom.get(), &state.bloomPixels},
                StateImage{gsBloom.get(), &state.gsBloomPixels},
            };
            forStateImages(images, [&](const StateImage &entry, const VkBufferImageCopy &region, size_t) {
                flipRows(staging.data + region.bufferOffset, entry.pixels->data(), entry.image->extent);
            });
            staging.dirty = true;
            if (!check(staging.flush(), "flush history upload", error) ||
                !runTransfer([&](VkCommandBuffer cmd) {
                    forStateImages(images, [&](const StateImage &entry, const VkBufferImageCopy &region, size_t) {
                        const auto image = entry.image->image;
                        discardColorForCopy(cmd, image);
                        vkCmdCopyBufferToImage(cmd, staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                        colorCopyReadyToSample(cmd, image);
                    });
                }, error))
                return false;

            m_previous = std::move(previous);
            m_bloom = std::move(bloom);
            m_gsBloom = std::move(gsBloom);
            m_pendingPrevious.reset();
            m_pendingBloom.reset();
            return true;
        }

    private:
        struct StateImage
        {
            const ColorImage *image;
            std::vector<uint8_t> *pixels;
        };

        struct Transfer
        {
            VkDevice device;
            VkCommandPool pool = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;

            ~Transfer()
            {
                if (fence)
                    vkDestroyFence(device, fence, nullptr);
                if (pool)
                    vkDestroyCommandPool(device, pool, nullptr);
            }
        };

        static bool check(VkResult result, const char *action, std::string &error)
        {
            if (result == VK_SUCCESS)
                return true;
            error = std::string("Vulkan temporal history could not ") + action + " (VkResult " + std::to_string(result) + ").";
            return false;
        }

        bool decode(const std::vector<uint8_t> &blob, detail::HistoryState &state, std::string &error) const
        {
            if (!detail::decodeHistoryState(blob, state, error))
                return false;
            const uint32_t dimension = m_context.properties.limits.maxImageDimension2D;
            if (state.width <= dimension && state.height <= dimension && (!state.gsBloom || dimension >= 64))
                return true;
            error = "The temporal history dimensions exceed the Vulkan device limits.";
            return false;
        }

        template<class Record> bool runTransfer(Record record, std::string &error) const
        {
            Transfer resources{m_context.device};
            VkCommandPoolCreateInfo pool{};
            pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            pool.queueFamilyIndex = m_context.graphicsQueueFamily;
            if (!check(vkCreateCommandPool(resources.device, &pool, nullptr, &resources.pool), "create command pool", error))
                return false;

            VkCommandBuffer cmd = VK_NULL_HANDLE;
            VkCommandBufferAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocation.commandPool = resources.pool;
            allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocation.commandBufferCount = 1;
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            VkFenceCreateInfo fence{};
            fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            if (!check(vkAllocateCommandBuffers(resources.device, &allocation, &cmd), "allocate commands", error) ||
                !check(vkCreateFence(resources.device, &fence, nullptr, &resources.fence), "create transfer fence", error) ||
                !check(vkBeginCommandBuffer(cmd, &begin), "start transfer commands", error))
                return false;

            record(cmd);
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            if (!check(vkEndCommandBuffer(cmd), "finish transfer commands", error))
                return false;
            {
                const std::lock_guard lock(m_context.queueMutex);
                if (!check(vkQueueSubmit(m_context.graphicsQueue, 1, &submit, resources.fence), "submit transfer", error))
                    return false;
            }
            const VkResult result = vkWaitForFences(resources.device, 1, &resources.fence, VK_TRUE, UINT64_MAX);
            if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
                m_context.waitIdle();
            return check(result, "wait for transfer", error);
        }

        template<class Visit> static void forStateImages(const std::array<StateImage, 3> &images, Visit visit)
        {
            size_t offset = 0;
            for (const auto &entry : images)
            {
                if (!entry.image)
                    continue;
                const auto extent = entry.image->extent;
                const size_t bytes = static_cast<size_t>(extent.width) * extent.height * 4u;
                VkBufferImageCopy region{};
                region.bufferOffset = offset;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {extent.width, extent.height, 1};
                visit(entry, region, bytes);
                offset += bytes;
            }
        }

        // Save states use GL's bottom-up row order on every renderer.
        static void flipRows(uint8_t *to, const uint8_t *from, VkExtent2D extent)
        {
            const size_t stride = static_cast<size_t>(extent.width) * 4u;
            for (uint32_t y = 0; y < extent.height; ++y)
                std::memcpy(to + y * stride, from + (extent.height - 1u - y) * stride, stride);
        }

        const Context &m_context;
        std::unique_ptr<ColorImage> m_previous, m_pendingPrevious, m_bloom, m_gsBloom, m_pendingBloom;
    };
}
