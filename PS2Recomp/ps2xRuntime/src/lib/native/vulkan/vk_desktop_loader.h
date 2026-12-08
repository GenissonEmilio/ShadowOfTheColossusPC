#pragma once

#include <vulkan/vulkan_core.h>

#include <string>

namespace native_renderer::vulkan
{
    // Load process-wide Vulkan trampolines before creating any Vulkan objects.
    bool initializeDesktopVulkanLoader(bool needsSurface, std::string &error);

#define SOTC_VK_CORE(name) extern PFN_##name name;
#define SOTC_VK_WSI(name) SOTC_VK_CORE(name)
#include "vk_desktop_functions.inc"
#undef SOTC_VK_WSI
#undef SOTC_VK_CORE
}
