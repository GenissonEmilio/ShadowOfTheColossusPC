#pragma once

#include <vulkan/vulkan_core.h>

#include <optional>
#include <string>

struct GLFWmonitor;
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
        void setFullscreen(bool enabled);
        bool fullscreen() const { return windowedBounds_.has_value(); }
        static bool supportsWindowPlacement();

        GLFWwindow *window() const { return window_; }
        VkExtent2D framebufferExtent() const;

    private:
        struct Bounds
        {
            int x, y, width, height;
        };

        static GLFWmonitor *monitorOverlapping(const Bounds &bounds);
        void coverMonitor(GLFWmonitor *monitor);

        GLFWwindow *window_ = nullptr;
        GLFWmonitor *fullscreenMonitor_ = nullptr;
        std::optional<Bounds> windowedBounds_;
        bool windowedDecorated_ = true;
        bool windowedMaximized_ = false;
    };
}
