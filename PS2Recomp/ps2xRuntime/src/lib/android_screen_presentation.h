#pragma once

#include "runtime/host_menu.h"

namespace ps2x::android
{
    // Android stores adaptive mode separately from the other screen options.
    // The guest's applied aspect matches the picture being presented after resize.
    constexpr int presentationScreenMode(int mode, bool movie, float appliedAspect)
    {
        if (movie)
            return hostmenu::kScreenFit;
        if (mode == hostmenu::kScreenFit || mode == hostmenu::kScreenWidescreen)
            return appliedAspect > hostmenu::kOriginalAspect ? hostmenu::kScreenWidescreen : hostmenu::kScreenFit;
        return mode;
    }

#if defined(PS2X_HAVE_VULKAN)
    float vulkanPresentationAspect(bool movie);
#endif
}
