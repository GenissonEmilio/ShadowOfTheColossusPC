#pragma once

#include <vulkan/vulkan_core.h>

#if defined(PS2X_VULKAN_OPTIONAL_LOADER)
#include "vk_desktop_loader.h"
#endif

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace native_renderer::vulkan
{
    struct ContextOptions
    {
        std::vector<const char *> instanceExtensions;

        // An empty callback creates an offscreen context. The context owns
        // the surface returned by the callback. The platform owns its window.
        std::function<VkResult(VkInstance, VkSurfaceKHR *)> createSurface;
    };

    class Context
    {
    public:
        Context() = default;
        ~Context();
        Context(const Context &) = delete;
        Context &operator=(const Context &) = delete;

        // Callers must release their dependent resources before reinitializing
        // or destroying the context.
        bool initialize(const ContextOptions &options, std::string &error);
        void shutdown();
        // Call after destroying presentation resources for the previous surface.
        // The caller must ensure the existing present queue supports its replacement.
        void replaceSurface(VkSurfaceKHR replacement);
        VkResult waitIdle() const;

        bool findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required, uint32_t &index,
                            VkMemoryPropertyFlags preferred = 0) const;
        bool supportsFormat(VkFormat format, VkImageTiling tiling, VkFormatFeatureFlags required) const;
        std::string deviceDescription() const;

        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkQueue graphicsQueue = VK_NULL_HANDLE;
        VkQueue presentQueue = VK_NULL_HANDLE;
        uint32_t graphicsQueueFamily = UINT32_MAX;
        uint32_t presentQueueFamily = UINT32_MAX;
        uint32_t apiVersion = 0;
        VkPhysicalDeviceProperties properties{};
        VkPhysicalDeviceFeatures features{}; // supported by the physical device
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        // Serialize queue operations when the window and render threads both
        // access the device. Calling waitIdle() also acquires this mutex.
        mutable std::mutex queueMutex;

    private:
        std::array<uint8_t, VK_UUID_SIZE> m_deviceUuid{};
        bool m_hasDeviceUuid = false;
    };
}
