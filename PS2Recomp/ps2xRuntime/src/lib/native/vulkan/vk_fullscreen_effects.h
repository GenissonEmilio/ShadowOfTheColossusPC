#pragma once

#include "vk_geometry_resources.h"

#include <array>
#include <vector>

namespace native_renderer
{
    struct ScreenBlur;
}

namespace native_renderer::vulkan
{
    enum class FullscreenMode : uint32_t
    {
        Copy, ShiftedCopy, DepthFog, DepthOfField, Glow, Downsample,
        BloomMask, BloomBlur, BloomHistory, BloomComposite, GsBloomMask, GsBloomHistory, GsBloomBlur, GsBloomComposite,
        ScreenBlur, ShadowMask, ShadowDarken, ShadowReduce, ShadowComposite,
    };
    enum class FullscreenBlend : uint8_t { Replace, Over, Add };

    // Match the push-constant block in effects.frag.
    struct FullscreenParams
    {
        std::array<float, 4> values{};
        std::array<float, 4> colour{};
        FullscreenMode mode = FullscreenMode::Copy;
        uint32_t count = 0;
        uint32_t focusZ = 0;
    };
    static_assert(sizeof(FullscreenParams) == 44);

    class FullscreenEffects
    {
    public:
        explicit FullscreenEffects(const Context &context) : m_context(context) {}
        ~FullscreenEffects();

        VkResult initialize(VkFormat colorFormat, VkRenderPass shadowMaskPass, VkRenderPass shadowDarkenPass);
        VkResult beginFrame();
        VkResult createFramebuffer(VkImageView output, VkExtent2D extent, VkFramebuffer &framebuffer) const;

        // Source color is already shader-readable, and source depth (if given) is
        // depth/stencil read-only. A loaded output stays color-attachment optimal.
        // Replacement into a scratch output discards its old contents and
        // transitions it to shader-read-only when the pass ends.
        VkResult draw(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent, VkImageView source,
                      const FullscreenParams &params, bool load = false, FullscreenBlend blend = FullscreenBlend::Replace,
                      VkImageView depth = VK_NULL_HANDLE, VkImageView source2 = VK_NULL_HANDLE);
        VkResult drawScreenBlur(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent, VkImageView source,
                                const ScreenBlur &blur);

        // The caller has opened a compatible render pass and set its viewport and scissor.
        VkResult resolveShadowStencil(VkCommandBuffer cmd, VkImageView placeholder, bool mask, float strength);

    private:
        VkResult createRenderPass(VkFormat format, bool load, VkRenderPass &pass);
        VkResult createPipelines(VkRenderPass shadowMaskPass, VkRenderPass shadowDarkenPass);
        VkResult descriptor(VkImageView color, VkImageView depth, VkImageView source2, VkDescriptorSet &set);
        void beginDraw(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent, VkDescriptorSet set,
                       bool load, FullscreenBlend blend);
        void drawGeometry(VkCommandBuffer cmd, const FullscreenParams &params);

        struct SourceSet
        {
            VkImageView color, depth, source2;
            VkDescriptorSet set;
        };

        const Context &m_context;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkPipelineLayout m_layout = VK_NULL_HANDLE;
        VkDescriptorPool m_pool = VK_NULL_HANDLE;
        VkSampler m_linear = VK_NULL_HANDLE, m_nearest = VK_NULL_HANDLE;
        VkRenderPass m_scratchPass = VK_NULL_HANDLE, m_loadPass = VK_NULL_HANDLE;
        std::array<VkPipeline, 3> m_pipelines{};
        VkPipeline m_shadowMask = VK_NULL_HANDLE, m_shadowDarken = VK_NULL_HANDLE;
        std::vector<SourceSet> m_sets;
    };

    struct FullscreenTarget
    {
        explicit FullscreenTarget(const Context &context) : context(context), image(context) {}
        ~FullscreenTarget()
        {
            if (framebuffer)
                vkDestroyFramebuffer(context.device, framebuffer, nullptr);
        }

        VkResult create(const FullscreenEffects &effects, VkFormat format, VkExtent2D size, VkImageUsageFlags extraUsage = 0)
        {
            extent = size;
            const auto result = image.create(size, format, 1,
                                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | extraUsage,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
            return result == VK_SUCCESS ? effects.createFramebuffer(image.view, size, framebuffer) : result;
        }

        const Context &context;
        Image image;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };
}
