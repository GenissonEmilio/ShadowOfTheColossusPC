#include "vk_surface_android.h"

#if defined(__ANDROID__)

#include <vulkan/vulkan_android.h>

namespace native_renderer::vulkan
{
    AndroidSurface::~AndroidSurface()
    {
        if (m_window)
            ANativeWindow_release(m_window);
    }

    void AndroidSurface::setWindow(ANativeWindow *window, const std::function<void()> &releasePresentation)
    {
        // A new INIT_WINDOW begins a new lifetime even if Android reuses the
        // window pointer. Retire presentation before considering pointer reuse.
        if (presentableWindow())
            releasePresentation();

        if (m_window == window)
            return;
        if (window)
            ANativeWindow_acquire(window);
        if (m_window)
            ANativeWindow_release(m_window);
        m_window = window;
    }

    void AndroidSurface::setResumed(bool resumed, const std::function<void()> &releasePresentation)
    {
        if (!resumed && presentableWindow())
            releasePresentation();
        m_resumed = resumed;
    }

    ANativeWindow *AndroidSurface::presentableWindow() const
    {
        return m_resumed ? m_window : nullptr;
    }

    VkExtent2D AndroidSurface::extent() const
    {
        auto *window = presentableWindow();
        if (!window)
            return {};

        const int width = ANativeWindow_getWidth(window);
        const int height = ANativeWindow_getHeight(window);
        if (width <= 0 || height <= 0)
            return {};
        return {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    }

    const char *AndroidSurface::instanceExtension()
    {
        return VK_KHR_ANDROID_SURFACE_EXTENSION_NAME;
    }

    VkResult AndroidSurface::create(VkInstance instance, ANativeWindow *window, VkSurfaceKHR *surface)
    {
        if (!surface)
            return VK_ERROR_INITIALIZATION_FAILED;
        *surface = VK_NULL_HANDLE;
        if (!instance || !window)
            return VK_ERROR_INITIALIZATION_FAILED;

        const auto createSurface = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
            vkGetInstanceProcAddr(instance, "vkCreateAndroidSurfaceKHR"));
        if (!createSurface)
            return VK_ERROR_EXTENSION_NOT_PRESENT;

        VkAndroidSurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        info.window = window;
        return createSurface(instance, &info, nullptr, surface);
    }
}

#endif
