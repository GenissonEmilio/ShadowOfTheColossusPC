#pragma once

#include <vulkan/vulkan_core.h>

#include <string>

struct GLFWwindow;

namespace native_renderer::vulkan
{
    struct ContextOptions;

    class DesktopSurface
    {
    public:
        DesktopSurface() = default;
        ~DesktopSurface();
        DesktopSurface(const DesktopSurface &) = delete;
        DesktopSurface &operator=(const DesktopSurface &) = delete;

        // Call on the GLFW main thread with a live GLFW session. Destroy the
        // corresponding Context before destroying this window or calling glfwTerminate.
        bool initialize(int width, int height, const char *title, std::string &error);
        void shutdown();
        bool contextOptions(ContextOptions &options, std::string &error) const;

        GLFWwindow *window() const { return window_; }
        VkExtent2D framebufferExtent() const;

    private:
        GLFWwindow *window_ = nullptr;
    };
}
