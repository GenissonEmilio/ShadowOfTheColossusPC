#pragma once

#include "vk_context.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <utility>

namespace native_renderer::vulkan
{
    class HostBuffer
    {
    public:
        explicit HostBuffer(const Context &context) : m_context(context) {}
        ~HostBuffer()
        {
            if (data)
                vkUnmapMemory(m_context.device, m_memory);
            if (buffer)
                vkDestroyBuffer(m_context.device, buffer, nullptr);
            if (m_memory)
                vkFreeMemory(m_context.device, m_memory, nullptr);
        }
        HostBuffer(const HostBuffer &) = delete;
        HostBuffer &operator=(const HostBuffer &) = delete;

        VkResult create(VkDeviceSize bytes, VkBufferUsageFlags usage, bool preferCachedReads = false)
        {
            VkBufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            info.size = bytes;
            info.usage = usage;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            VkResult result = vkCreateBuffer(m_context.device, &info, nullptr, &buffer);
            if (result != VK_SUCCESS)
                return result;

            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(m_context.device, buffer, &requirements);
            uint32_t type = 0;
            if (!m_context.findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, type,
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            const uint32_t originalType = type;

            // Draw preparation reads positions and indices on the CPU. When
            // possible, use a CPU-cached type on the same heap without losing
            // coherence or changing the GPU locality of these allocations.
            if (preferCachedReads)
            {
                const auto &original = m_context.memoryProperties.memoryTypes[type];
                const auto required = original.propertyFlags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
                for (uint32_t i = 0; i < m_context.memoryProperties.memoryTypeCount; ++i)
                {
                    const auto &memoryType = m_context.memoryProperties.memoryTypes[i];
                    if ((requirements.memoryTypeBits & (uint32_t{1} << i)) && memoryType.heapIndex == original.heapIndex &&
                        (memoryType.propertyFlags & required) == required)
                    {
                        type = i;
                        break;
                    }
                }
            }
            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = type;
            result = vkAllocateMemory(m_context.device, &allocation, nullptr, &m_memory);
            if (type != originalType && (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY))
            {
                type = originalType;
                allocation.memoryTypeIndex = type;
                result = vkAllocateMemory(m_context.device, &allocation, nullptr, &m_memory);
            }
            if (result != VK_SUCCESS)
                return result;
            const auto flags = m_context.memoryProperties.memoryTypes[type].propertyFlags;
            m_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            hostCached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;

            result = vkBindBufferMemory(m_context.device, buffer, m_memory, 0);
            if (result != VK_SUCCESS)
                return result;
            void *mapped = nullptr;
            result = vkMapMemory(m_context.device, m_memory, 0, VK_WHOLE_SIZE, 0, &mapped);
            if (result == VK_SUCCESS)
            {
                data = static_cast<uint8_t *>(mapped);
                size = bytes;
            }
            return result;
        }

        VkResult flush()
        {
            if (!dirty)
                return VK_SUCCESS;
            const auto range = memoryRange();
            const VkResult result = m_coherent ? VK_SUCCESS : vkFlushMappedMemoryRanges(m_context.device, 1, &range);
            if (result == VK_SUCCESS)
                dirty = false;
            return result;
        }

        VkResult invalidate() const
        {
            if (m_coherent)
                return VK_SUCCESS;
            const auto range = memoryRange();
            return vkInvalidateMappedMemoryRanges(m_context.device, 1, &range);
        }

        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        uint8_t *data = nullptr;
        bool dirty = false;
        bool hostCached = false;

    private:
        VkMappedMemoryRange memoryRange() const
        {
            VkMappedMemoryRange range{};
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = m_memory;
            range.size = VK_WHOLE_SIZE;
            return range;
        }

        const Context &m_context;
        VkDeviceMemory m_memory = VK_NULL_HANDLE;
        bool m_coherent = false;
    };

    struct BufferSlice
    {
        std::shared_ptr<HostBuffer> storage;
        VkDeviceSize offset = 0;
    };

    // A page can be reused once all its slices have retired. Meshes and
    // pending texture copies retain their page until the submission finishes.
    class HostArena
    {
    public:
        HostArena(const Context &context, VkBufferUsageFlags usage) : m_context(context), m_usage(usage) {}

        void keepRetiredPages() { m_keepRetiredPages = true; }
        void preferCachedReads() { m_preferCachedReads = true; }

        VkResult allocate(VkDeviceSize bytes, BufferSlice &slice, VkDeviceSize vertexStride = 0)
        {
            if (m_page && m_page.use_count() == 1)
                m_tail = 0;
            // Keep concurrently written and GPU-read slices in different
            // atoms on devices with non-coherent host memory.
            const VkDeviceSize alignment = std::max<VkDeviceSize>(4, m_context.properties.limits.nonCoherentAtomSize);
            auto aligned = (m_tail + alignment - 1) & ~(alignment - 1);
            // Round forward from the first free atom. Vertex strides need
            // not be powers of two, and the preceding slice can be indices.
            if (vertexStride)
                aligned = ((aligned + vertexStride - 1) / vertexStride) * vertexStride;
            if (m_page && aligned <= m_page->size && bytes <= m_page->size - aligned)
            {
                slice = {m_page, aligned};
                m_tail = aligned + bytes;
                return VK_SUCCESS;
            }

            std::shared_ptr<HostBuffer> page;
            if (m_keepRetiredPages && bytes <= kPageSize)
            {
                for (auto &retired : m_retired)
                {
                    if (retired && retired.use_count() == 1)
                    {
                        page = std::move(retired);
                        break;
                    }
                }
            }
            if (!page)
            {
                page = std::make_shared<HostBuffer>(m_context);
                const VkResult result = page->create(std::max(kPageSize, bytes), m_usage, m_preferCachedReads);
                if (result != VK_SUCCESS)
                    return result;
            }

            // Retain only standard pages. Slices in pending submissions keep
            // their own reference, even if the arena's small cache fills up.
            if (m_keepRetiredPages && m_page && m_page->size == kPageSize)
            {
                m_retired[m_nextRetired] = std::move(m_page);
                m_nextRetired = (m_nextRetired + 1) % m_retired.size();
            }
            m_page = std::move(page);
            slice = {m_page, 0};
            m_tail = bytes;
            return VK_SUCCESS;
        }

        void reset()
        {
            m_page.reset();
            m_retired = {};
            m_nextRetired = 0;
            m_tail = 0;
        }

    private:
        static constexpr VkDeviceSize kPageSize = 4u * 1024u * 1024u;

        const Context &m_context;
        const VkBufferUsageFlags m_usage;
        std::shared_ptr<HostBuffer> m_page;
        std::array<std::shared_ptr<HostBuffer>, 2> m_retired;
        std::size_t m_nextRetired = 0;
        VkDeviceSize m_tail = 0;
        bool m_keepRetiredPages = false;
        bool m_preferCachedReads = false;
    };

    class Image
    {
    public:
        explicit Image(const Context &context) : m_context(context) {}
        ~Image()
        {
            if (view)
                vkDestroyImageView(m_context.device, view, nullptr);
            if (image)
                vkDestroyImage(m_context.device, image, nullptr);
            if (m_memory)
                vkFreeMemory(m_context.device, m_memory, nullptr);
        }
        Image(const Image &) = delete;
        Image &operator=(const Image &) = delete;

        VkResult create(VkExtent2D extent, VkFormat format, uint32_t levels, VkImageUsageFlags usage, VkImageAspectFlags aspect)
        {
            VkImageCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            info.imageType = VK_IMAGE_TYPE_2D;
            info.format = format;
            info.extent = {extent.width, extent.height, 1};
            info.mipLevels = levels;
            info.arrayLayers = 1;
            info.samples = VK_SAMPLE_COUNT_1_BIT;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage = usage;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkResult result = vkCreateImage(m_context.device, &info, nullptr, &image);
            if (result != VK_SUCCESS)
                return result;

            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(m_context.device, image, &requirements);
            uint32_t type = 0;
            if (!m_context.findMemoryType(requirements.memoryTypeBits, 0, type, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                return VK_ERROR_FEATURE_NOT_PRESENT;

            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = type;
            result = vkAllocateMemory(m_context.device, &allocation, nullptr, &m_memory);
            if (result != VK_SUCCESS)
                return result;
            m_allocationBytes = requirements.size;

            result = vkBindImageMemory(m_context.device, image, m_memory, 0);
            if (result != VK_SUCCESS)
                return result;

            range = {aspect, 0, levels, 0, 1};
            VkImageViewCreateInfo viewInfo{};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            viewInfo.subresourceRange = range;
            return vkCreateImageView(m_context.device, &viewInfo, nullptr, &view);
        }

        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkImageSubresourceRange range{};
        VkDeviceSize allocationBytes() const { return m_allocationBytes; }

    private:
        const Context &m_context;
        VkDeviceMemory m_memory = VK_NULL_HANDLE;
        VkDeviceSize m_allocationBytes = 0;
    };
}
