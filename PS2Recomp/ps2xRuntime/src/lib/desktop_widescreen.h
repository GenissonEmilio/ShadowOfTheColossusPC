#pragma once

#include "runtime/desktop_video.h"
#include "runtime/host_menu.h"

namespace desktop_video
{
    // The host requests a drawable aspect and the game acknowledges it after
    // updating its projection. These values are private to the host build.
    inline std::atomic<float> widescreenTargetAspect{hostmenu::kWidescreenAspect};
    inline std::atomic<float> widescreenAppliedAspect{hostmenu::kWidescreenAspect};

    void updateWidescreenTarget(int drawableWidth, int drawableHeight);
    // Keep the X11 OpenGL window hideable when Vulkan uses a second window.
    void setFullscreen(bool enabled, bool hasVulkanCompanion);
    Rectangle destination(int width, int height, int sourceWidth, int sourceHeight, int mode,
                          float widescreenAspect);
}
