#include "vk_surface_desktop.h"
#include "vk_context.h"

#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif
#include <GLFW/glfw3.h>

#include <algorithm>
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
        fullscreenMonitor_ = nullptr;
        windowedBounds_.reset();
    }

    GLFWmonitor *DesktopSurface::monitorOverlapping(const Bounds &bounds)
    {
        int count = 0;
        GLFWmonitor **monitors = glfwGetMonitors(&count);
        GLFWmonitor *result = nullptr;
        int64_t largestArea = 0;
        for (int i = 0; i < count; ++i)
        {
            const GLFWvidmode *mode = glfwGetVideoMode(monitors[i]);
            if (!mode)
                continue;
            int x, y;
            glfwGetMonitorPos(monitors[i], &x, &y);
            const int width = std::max(0, std::min(x + mode->width, bounds.x + bounds.width) - std::max(x, bounds.x));
            const int height = std::max(0, std::min(y + mode->height, bounds.y + bounds.height) - std::max(y, bounds.y));
            const auto area = static_cast<int64_t>(width) * height;
            if (area > largestArea)
            {
                largestArea = area;
                result = monitors[i];
            }
        }
        return result;
    }

    bool DesktopSurface::supportsWindowPlacement()
    {
#if defined(GLFW_PLATFORM_WAYLAND)
        return glfwGetPlatform() != GLFW_PLATFORM_WAYLAND;
#else
        return true;
#endif
    }

    void DesktopSurface::coverMonitor(GLFWmonitor *monitor)
    {
        const GLFWvidmode *mode = monitor ? glfwGetVideoMode(monitor) : nullptr;
        if (!mode)
            return;

        fullscreenMonitor_ = monitor;
        // Keep the current mode and normal window stacking. Wayland delegates
        // fullscreen and placement to the compositor.
        if (!supportsWindowPlacement())
        {
            glfwSetWindowMonitor(window_, monitor, 0, 0, mode->width, mode->height, GLFW_DONT_CARE);
            return;
        }

        int x, y;
        glfwGetMonitorPos(monitor, &x, &y);
        glfwSetWindowAttrib(window_, GLFW_DECORATED, GLFW_FALSE);
        glfwSetWindowPos(window_, x, y);
        glfwSetWindowSize(window_, mode->width, mode->height);
    }

    void DesktopSurface::setFullscreen(bool enabled)
    {
        if (!window_)
            return;

        const bool movable = supportsWindowPlacement();
        if (enabled && !fullscreen())
        {
            Bounds windowed{};
            if (movable)
                glfwGetWindowPos(window_, &windowed.x, &windowed.y);
            glfwGetWindowSize(window_, &windowed.width, &windowed.height);
            GLFWmonitor *monitor = movable ? monitorOverlapping(windowed) : nullptr;
            if (!monitor)
                monitor = glfwGetPrimaryMonitor();
            if (!monitor || !glfwGetVideoMode(monitor))
                return;

            windowedDecorated_ = glfwGetWindowAttrib(window_, GLFW_DECORATED) != GLFW_FALSE;
            windowedMaximized_ = glfwGetWindowAttrib(window_, GLFW_MAXIMIZED) != GLFW_FALSE;
            if (windowedMaximized_)
            {
                glfwRestoreWindow(window_);
                if (movable)
                    glfwGetWindowPos(window_, &windowed.x, &windowed.y);
                glfwGetWindowSize(window_, &windowed.width, &windowed.height);
            }
            windowedBounds_ = windowed;
            coverMonitor(monitor);
        }
        else if (enabled)
        {
            int count = 0;
            GLFWmonitor **monitors = glfwGetMonitors(&count);
            for (int i = 0; i < count; ++i)
                if (monitors[i] == fullscreenMonitor_)
                    return;
            coverMonitor(glfwGetPrimaryMonitor());
        }
        else if (fullscreen())
        {
            auto bounds = *windowedBounds_;
            windowedBounds_.reset();
            fullscreenMonitor_ = nullptr;
            if (!movable)
                glfwSetWindowMonitor(window_, nullptr, 0, 0, bounds.width, bounds.height, GLFW_DONT_CARE);
            else
            {
                GLFWmonitor *primary = glfwGetPrimaryMonitor();
                if (primary && !monitorOverlapping(bounds))
                {
                    int width, height;
                    glfwGetMonitorWorkarea(primary, &bounds.x, &bounds.y, &width, &height);
                }
                glfwSetWindowAttrib(window_, GLFW_DECORATED, windowedDecorated_);
                glfwSetWindowSize(window_, bounds.width, bounds.height);
                glfwSetWindowPos(window_, bounds.x, bounds.y);
            }
            if (windowedMaximized_)
                glfwMaximizeWindow(window_);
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
