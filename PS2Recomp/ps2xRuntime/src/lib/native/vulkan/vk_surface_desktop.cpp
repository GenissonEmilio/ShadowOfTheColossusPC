#include "vk_surface_desktop.h"
#include "vk_context.h"

#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif
#include <GLFW/glfw3.h>

#include <cstdint>

namespace native_renderer::vulkan
{
    DesktopSurface::~DesktopSurface()
    {
        shutdown();
    }

    bool DesktopSurface::initialize(int width, int height, const char *title, std::string &error)
    {
        error.clear();
        if (window_ || width <= 0 || height <= 0 || !title)
        {
            error = "Invalid Vulkan desktop window initialization";
            return false;
        }

#if defined(PS2X_VULKAN_OPTIONAL_LOADER)
        if (!initializeDesktopVulkanLoader(true, error))
            return false;
#endif

        uint32_t extensionCount = 0;
        if (!glfwGetRequiredInstanceExtensions(&extensionCount) || extensionCount == 0)
        {
            const char *description = nullptr;
            glfwGetError(&description);
            error = description ? description : "GLFW Vulkan surface extensions are unavailable";
            return false;
        }

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        window_ = glfwCreateWindow(width, height, title, nullptr, nullptr);
        glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
        if (!window_)
        {
            const char *description = nullptr;
            glfwGetError(&description);
            error = description ? description : "Could not create the Vulkan desktop window";
            return false;
        }
        return true;
    }

    void DesktopSurface::shutdown()
    {
        if (window_)
        {
            glfwDestroyWindow(window_);
            window_ = nullptr;
        }
    }

    bool DesktopSurface::contextOptions(ContextOptions &options, std::string &error) const
    {
        error.clear();
        if (!window_)
        {
            error = "The Vulkan desktop window is unavailable";
            return false;
        }

        uint32_t count = 0;
        const char **extensions = glfwGetRequiredInstanceExtensions(&count);
        if (!extensions || count == 0)
        {
            error = "GLFW Vulkan surface extensions are unavailable";
            return false;
        }

        options.instanceExtensions.insert(options.instanceExtensions.end(), extensions, extensions + count);
        options.createSurface = [window = window_](VkInstance instance, VkSurfaceKHR *surface) {
            return glfwCreateWindowSurface(instance, window, nullptr, surface);
        };
        return true;
    }

    VkExtent2D DesktopSurface::framebufferExtent() const
    {
        if (!window_ || glfwGetWindowAttrib(window_, GLFW_ICONIFIED))
            return {};

        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window_, &width, &height);
        if (width <= 0 || height <= 0)
            return {};
        return {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    }
}
