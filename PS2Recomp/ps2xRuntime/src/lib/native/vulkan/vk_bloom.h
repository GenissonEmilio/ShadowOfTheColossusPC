#pragma once

#include "vk_fullscreen_effects.h"
#include "runtime/native_renderer.h"

namespace native_renderer::vulkan
{
    struct BloomQuality
    {
        bool gs = true;
        int rounds = 1;
        float spread = 1.0f;
    };

    struct BloomDestination
    {
        VkFramebuffer output;
        VkExtent2D extent;
        VkImageView depth, fallback;
    };

    // The ordinary scene bloom. PAL's separate solar flare uses a different
    // mask and history and does not belong to this pass.
    class BloomPass
    {
    public:
        BloomPass(const Context &context, FullscreenEffects &effects) : m_context(context), m_effects(effects) {}

        static VkExtent2D historyExtent(VkExtent2D scene, BloomQuality quality);
        VkResult prepare(VkExtent2D scene, BloomQuality quality);
        VkResult record(VkCommandBuffer cmd, const BloomDestination &scene, const Bloom &bloom,
                        BloomQuality quality, VkImageView previous, const FullscreenTarget *&history);

    private:
        const Context &m_context;
        FullscreenEffects &m_effects;
        std::array<std::unique_ptr<FullscreenTarget>, 7> m_scratch;
    };
}
