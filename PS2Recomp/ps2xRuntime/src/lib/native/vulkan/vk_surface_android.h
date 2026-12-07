#pragma once

#if defined(__ANDROID__)

#include <android/native_window.h>
#include <vulkan/vulkan_core.h>

#include <functional>

namespace native_renderer::vulkan
{
    // Use on the presentation thread, with the native window reserved for Vulkan.
    // Forward APP_CMD_INIT_WINDOW to setWindow(app->window) and
    // APP_CMD_TERM_WINDOW / APP_CMD_DESTROY to setWindow(nullptr).
    // Forward APP_CMD_RESUME / APP_CMD_PAUSE / APP_CMD_STOP to setResumed.
    class AndroidSurface
    {
    public:
        AndroidSurface() = default;
        ~AndroidSurface();
        AndroidSurface(const AndroidSurface &) = delete;
        AndroidSurface &operator=(const AndroidSurface &) = delete;

        // The callback must retire the swapchain and destroy its VkSurfaceKHR
        // synchronously. In particular, TERM_WINDOW must finish before returning
        // control to the native app glue. Callers also do this before destruction.
        void setWindow(ANativeWindow *window, const std::function<void()> &releasePresentation);
        void setResumed(bool resumed, const std::function<void()> &releasePresentation);

        ANativeWindow *presentableWindow() const;
        VkExtent2D extent() const;

        static const char *instanceExtension();
        // The caller owns the VkSurfaceKHR returned on success.
        static VkResult create(VkInstance instance, ANativeWindow *window, VkSurfaceKHR *surface);

    private:
        ANativeWindow *m_window = nullptr;
        bool m_resumed = false;
    };
}

#endif
