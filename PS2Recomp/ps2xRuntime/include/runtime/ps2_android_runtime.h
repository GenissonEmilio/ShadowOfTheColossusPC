#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#if defined(PS2X_HAVE_VULKAN)
#include <span>
#endif
#include <string>
#include <vector>

namespace ps2x::android
{
    inline constexpr float kOriginalAspect = 4.0f / 3.0f;

    struct LaunchPaths
    {
        std::string discDirectory;
        std::string bootElf;
        std::string saveDirectory;
        std::string logFile;
        int resolutionPercent = 100;
    };

    struct PadInput
    {
        uint16_t buttons = 0; // Active-high DualShock 2 mask.
        float lx = 0, ly = 0, rx = 0, ry = 0;
    };

    LaunchPaths launchPaths();
    PadInput padInput();
    // Zero asks for the original 4:3 presentation.
    float requestedWidescreenAspect();
    // Published by the guest thread once it updates the camera projection.
    void setActiveWidescreenAspect(float aspect);
    float activeWidescreenAspect();
    bool paused();
    std::chrono::steady_clock::duration waitWhilePaused(const std::atomic<bool> &stopRequested);
    void wakeGuest();
    void wakeHost();
    void initializeOptions();
    void setPresentationOptions(bool fxaa, bool frameGeneration, bool fsr);
    void setMaxAnisotropy(float amount);
    float displayRefreshRate();
    const std::vector<uint8_t> &runnerBuildId();
    bool initializeRenderer();
    void shutdownRenderer();
    // Published by the window thread after drawing a leased GLES frame.
    void setSharedGlesFrameVisible(bool visible);
    bool sharedGlesFrameVisible();
#if defined(PS2X_HAVE_VULKAN)
    bool directVulkanPresentation();
    bool directVulkanFrameVisible();
    void setVulkanFallback(bool active, bool movie);
    bool presentVulkanFallbackFrame(std::span<const uint8_t> rgba, uint32_t width, uint32_t height);
#endif
}
