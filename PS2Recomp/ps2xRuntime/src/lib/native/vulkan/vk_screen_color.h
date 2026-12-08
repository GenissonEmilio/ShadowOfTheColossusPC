#pragma once

#include "runtime/native_renderer.h"
#include "vk_color_image.h"

#include <vector>

namespace native_renderer::vulkan
{
    enum class ScreenSource { Reduced, Full, Previous };
    inline constexpr uint32_t WaterCaptureOrder = 9;

    struct ScreenCapture
    {
        uint32_t order;
        bool water = false;
        bool haze = false;
    };

    class ScreenCopyPlan
    {
    public:
        ScreenCopyPlan(bool previousReady, float waterSetting, float hazeSetting, float effectDetail)
        {
            reset(previousReady, waterSetting, hazeSetting, effectDetail);
        }

        void reset(bool previousReady, float waterSetting, float hazeSetting, float effectDetail)
        {
            m_waterSource = source(previousReady, waterSetting);
            m_hazeSource = source(previousReady, hazeSetting);
            m_effectSize = 256u << static_cast<uint32_t>(std::min(2.0f, std::max(0.0f, effectDetail + 0.5f)));
            m_reflectionSource = false;
            m_reflectionSample = false;
            m_captures.clear();
        }

        void add(const DrawState &state)
        {
            m_reflectionSource |= state.reflectionSource;
            m_reflectionSample |= state.reflectionSample && !state.reflectionSource;
            if (state.refractionSample && m_waterSource != ScreenSource::Previous)
                capture(WaterCaptureOrder).water = true;
            if (state.screenCopy && m_hazeSource != ScreenSource::Previous)
                capture(state.order).haze = true;
        }

        const std::vector<ScreenCapture> &captures() const { return m_captures; }
        ScreenSource waterSource() const { return m_waterSource; }
        ScreenSource hazeSource() const { return m_hazeSource; }
        uint32_t reflectionSize() const { return m_effectSize; }
        bool hasReflection() const { return m_reflectionSource && m_reflectionSample; }

    private:
        static ScreenSource source(bool previousReady, float setting)
        {
            if (setting >= 1.5f && previousReady)
                return ScreenSource::Previous;
            return setting >= 0.5f && setting < 1.5f ? ScreenSource::Full : ScreenSource::Reduced;
        }

        ScreenCapture &capture(uint32_t order)
        {
            const auto where = std::lower_bound(m_captures.begin(), m_captures.end(), order,
                                                [](const auto &event, uint32_t layer) { return event.order < layer; });
            if (where != m_captures.end() && where->order == order)
                return *where;
            return *m_captures.insert(where, ScreenCapture{order});
        }

        ScreenSource m_waterSource, m_hazeSource;
        uint32_t m_effectSize;
        bool m_reflectionSource, m_reflectionSample;
        std::vector<ScreenCapture> m_captures;
    };

    class ScreenColor
    {
    public:
        explicit ScreenColor(const Context &context) : m_context(context) {}

        VkResult prepare(VkExtent2D extent, const ScreenCopyPlan &plan)
        {
            const auto &captures = plan.captures();
            if (std::any_of(captures.begin(), captures.end(), [](auto capture) { return capture.water; }))
            {
                const VkResult result = prepareCapture(m_water, extent, plan.waterSource(), plan.reflectionSize());
                if (result != VK_SUCCESS)
                    return result;
            }
            if (std::any_of(captures.begin(), captures.end(), [](auto capture) { return capture.haze; }))
                return prepareCapture(m_haze, extent, plan.hazeSource(), 256u);
            return VK_SUCCESS;
        }

        // The scene stays in TRANSFER_SRC_OPTIMAL for this event. Its layer
        // and all following draws execute only after the capture.
        void recordCapture(VkCommandBuffer cmd, VkImage scene, VkExtent2D extent, const ScreenCapture &capture) const
        {
            if (capture.water)
                recordCopy(cmd, scene, extent, m_water);
            if (capture.haze)
                recordCopy(cmd, scene, extent, m_haze);
        }

        VkImageView waterView() const { return m_water.color ? m_water.color->view : VK_NULL_HANDLE; }
        VkImageView hazeView() const { return m_haze.color ? m_haze.color->view : VK_NULL_HANDLE; }

    private:
        struct CopyTarget
        {
            std::unique_ptr<ColorImage> color, half;
        };

        VkResult prepareCapture(CopyTarget &target, VkExtent2D extent, ScreenSource source, uint32_t size)
        {
            const bool reduced = source == ScreenSource::Reduced;
            if (reduced && !m_context.supportsFormat(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
                                                     VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                                     VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            const VkResult result = ensureColorImage(m_context, reduced ? VkExtent2D{size, size} : extent, target.color);
            if (result != VK_SUCCESS)
                return result;
            if (reduced)
                return ensureColorImage(m_context, {size / 2u, size / 2u}, target.half);
            target.half.reset();
            return VK_SUCCESS;
        }

        static void recordCopy(VkCommandBuffer cmd, VkImage scene, VkExtent2D extent, const CopyTarget &target)
        {
            const VkImage color = target.color->image;
            discardColorForCopy(cmd, color);
            copyColor(cmd, scene, extent, *target.color);
            if (target.half)
            {
                // The GS copy reduces to half size and then blurs by
                // magnifying that intermediate back to the effect size.
                const auto toTransferSource = [&](VkImage image) {
                    transitionColor(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                };
                const VkImage half = target.half->image;
                toTransferSource(color);
                discardColorForCopy(cmd, half);
                copyColor(cmd, color, target.color->extent, *target.half);
                toTransferSource(half);
                transitionColor(cmd, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                copyColor(cmd, half, target.half->extent, *target.color);
            }
            colorCopyReadyToSample(cmd, color);
        }

        const Context &m_context;
        CopyTarget m_water, m_haze;
    };
}
