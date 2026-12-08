#include "vulkan/vk_context.h"

#include <cstdio>

int main()
{
    using namespace native_renderer::vulkan;

    Context context;
    ContextOptions options;
    bool requestedSurface = false;
    options.createSurface = [&](VkInstance, VkSurfaceKHR *) {
        requestedSurface = true;
        return VK_ERROR_INITIALIZATION_FAILED;
    };

    std::string error;
    if (context.initialize(options, error) || error != "Vulkan system loader is unavailable" ||
        context.instance || context.device || requestedSurface)
    {
        std::fprintf(stderr, "FAIL: missing Vulkan loader did not return a recoverable error (%s)\n",
                     error.c_str());
        return 1;
    }
    return 0;
}
