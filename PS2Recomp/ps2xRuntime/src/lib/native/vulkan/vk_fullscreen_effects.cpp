#include "vk_fullscreen_effects.h"
#include "vk_bloom.h"
#include "../native_backend.h"
#include "shaders/native_effects_spv.h"

#include <cmath>

namespace native_renderer::vulkan
{
    namespace
    {
        constexpr uint32_t kSourceSets = 32;
        constexpr VkShaderStageFlags kEffectStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        VkResult createSampler(VkDevice device, VkFilter filter, VkSampler &sampler)
        {
            VkSamplerCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            info.magFilter = filter;
            info.minFilter = filter;
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            return vkCreateSampler(device, &info, nullptr, &sampler);
        }
    }

    FullscreenEffects::~FullscreenEffects()
    {
        const auto device = m_context.device;
        if (!device)
            return;
        for (const auto pipeline : m_pipelines)
            if (pipeline)
                vkDestroyPipeline(device, pipeline, nullptr);
        if (m_shadowMask)
            vkDestroyPipeline(device, m_shadowMask, nullptr);
        if (m_shadowDarken)
            vkDestroyPipeline(device, m_shadowDarken, nullptr);
        if (m_loadPass)
            vkDestroyRenderPass(device, m_loadPass, nullptr);
        if (m_scratchPass)
            vkDestroyRenderPass(device, m_scratchPass, nullptr);
        if (m_nearest)
            vkDestroySampler(device, m_nearest, nullptr);
        if (m_linear)
            vkDestroySampler(device, m_linear, nullptr);
        if (m_pool)
            vkDestroyDescriptorPool(device, m_pool, nullptr);
        if (m_layout)
            vkDestroyPipelineLayout(device, m_layout, nullptr);
        if (m_setLayout)
            vkDestroyDescriptorSetLayout(device, m_setLayout, nullptr);
    }

    VkResult FullscreenEffects::initialize(VkFormat colorFormat, VkRenderPass shadowMaskPass, VkRenderPass shadowDarkenPass)
    {
        const auto device = m_context.device;
        constexpr auto imageType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, imageType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, imageType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, imageType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo descriptor{};
        descriptor.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        descriptor.bindingCount = static_cast<uint32_t>(std::size(bindings));
        descriptor.pBindings = bindings;
        auto result = vkCreateDescriptorSetLayout(device, &descriptor, nullptr, &m_setLayout);
        if (result != VK_SUCCESS)
            return result;

        const VkPushConstantRange range{kEffectStages, 0, sizeof(FullscreenParams)};
        VkPipelineLayoutCreateInfo layout{};
        layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &m_setLayout;
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &range;
        result = vkCreatePipelineLayout(device, &layout, nullptr, &m_layout);
        if (result != VK_SUCCESS)
            return result;

        const VkDescriptorPoolSize poolSize{imageType, kSourceSets * 3};
        VkDescriptorPoolCreateInfo pool{};
        pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool.maxSets = kSourceSets;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &poolSize;
        result = vkCreateDescriptorPool(device, &pool, nullptr, &m_pool);
        if (result != VK_SUCCESS)
            return result;

        if ((result = createSampler(device, VK_FILTER_LINEAR, m_linear)) != VK_SUCCESS ||
            (result = createSampler(device, VK_FILTER_NEAREST, m_nearest)) != VK_SUCCESS ||
            (result = createRenderPass(colorFormat, false, m_scratchPass)) != VK_SUCCESS ||
            (result = createRenderPass(colorFormat, true, m_loadPass)) != VK_SUCCESS)
            return result;

        m_sets.reserve(kSourceSets);
        return createPipelines(shadowMaskPass, shadowDarkenPass);
    }

    VkResult FullscreenEffects::createRenderPass(VkFormat format, bool load, VkRenderPass &pass)
    {
        VkAttachmentDescription attachment{};
        attachment.format = format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = load ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = load ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;

        constexpr auto colorStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr auto shaderStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr auto colorReadWrite = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        // Scratch images are reused in ping-pong reductions. Finish any old
        // samples before replacing the image and make the new write visible.
        const VkSubpassDependency dependencies[] = {
            {VK_SUBPASS_EXTERNAL, 0, colorStage | shaderStage, colorStage,
             colorReadWrite | VK_ACCESS_SHADER_READ_BIT, colorReadWrite, 0},
            {0, VK_SUBPASS_EXTERNAL, colorStage, colorStage | shaderStage,
             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, colorReadWrite | VK_ACCESS_SHADER_READ_BIT, 0},
        };
        VkRenderPassCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        info.attachmentCount = 1;
        info.pAttachments = &attachment;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        info.dependencyCount = static_cast<uint32_t>(std::size(dependencies));
        info.pDependencies = dependencies;
        return vkCreateRenderPass(m_context.device, &info, nullptr, &pass);
    }

    VkResult FullscreenEffects::createPipelines(VkRenderPass shadowMaskPass, VkRenderPass shadowDarkenPass)
    {
        const auto device = m_context.device;
        const auto shaderModule = [device](const uint32_t *words, size_t bytes, VkShaderModule &module) {
            VkShaderModuleCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            info.codeSize = bytes;
            info.pCode = words;
            return vkCreateShaderModule(device, &info, nullptr, &module);
        };

        using namespace vulkan_shaders;
        VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
        auto result = shaderModule(kEffectsVertexSpv, sizeof(kEffectsVertexSpv), vertex);
        if (result == VK_SUCCESS)
            result = shaderModule(kEffectsFragmentSpv, sizeof(kEffectsFragmentSpv), fragment);
        if (result == VK_SUCCESS)
        {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex;
            stages[0].pName = "main";
            stages[1] = stages[0];
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment;

            VkPipelineVertexInputStateCreateInfo vertices{};
            vertices.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            VkPipelineInputAssemblyStateCreateInfo assembly{};
            assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{};
            viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            viewport.viewportCount = 1;
            viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{};
            raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo samples{};
            samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState color{};
            color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                   VK_COLOR_COMPONENT_A_BIT;
            color.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            color.colorBlendOp = VK_BLEND_OP_ADD;
            color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            color.alphaBlendOp = VK_BLEND_OP_ADD;
            VkPipelineColorBlendStateCreateInfo blend{};
            blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            blend.attachmentCount = 1;
            blend.pAttachments = &color;

            const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{};
            dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic.dynamicStateCount = static_cast<uint32_t>(std::size(states));
            dynamic.pDynamicStates = states;
            VkGraphicsPipelineCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            info.stageCount = static_cast<uint32_t>(std::size(stages));
            info.pStages = stages;
            info.pVertexInputState = &vertices;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &samples;
            info.pColorBlendState = &blend;
            info.pDynamicState = &dynamic;
            info.layout = m_layout;
            info.renderPass = m_scratchPass;

            for (size_t i = 0; i < m_pipelines.size() && result == VK_SUCCESS; ++i)
            {
                const auto mode = static_cast<FullscreenBlend>(i);
                color.blendEnable = mode != FullscreenBlend::Replace;
                color.srcColorBlendFactor = mode == FullscreenBlend::Add ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
                color.dstColorBlendFactor = mode == FullscreenBlend::Add ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipelines[i]);
            }
            if (result == VK_SUCCESS && shadowMaskPass)
            {
                VkPipelineDepthStencilStateCreateInfo depth{};
                depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
                depth.stencilTestEnable = VK_TRUE;
                depth.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_KEEP,
                               VK_COMPARE_OP_NOT_EQUAL, 0xffu, 0xffu, 0};
                depth.back = depth.front;
                info.pDepthStencilState = &depth;
                info.renderPass = shadowMaskPass;

                color.blendEnable = VK_FALSE;
                result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &m_shadowMask);
                if (result == VK_SUCCESS)
                {
                    info.renderPass = shadowDarkenPass;
                    color.blendEnable = VK_TRUE;
                    color.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
                    color.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &m_shadowDarken);
                }
            }
        }
        if (fragment)
            vkDestroyShaderModule(device, fragment, nullptr);
        if (vertex)
            vkDestroyShaderModule(device, vertex, nullptr);
        return result;
    }

    VkResult FullscreenEffects::beginFrame()
    {
        m_sets.clear();
        return vkResetDescriptorPool(m_context.device, m_pool, 0);
    }

    VkResult FullscreenEffects::createFramebuffer(VkImageView output, VkExtent2D extent, VkFramebuffer &framebuffer) const
    {
        VkFramebufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        info.renderPass = m_scratchPass;
        info.attachmentCount = 1;
        info.pAttachments = &output;
        info.width = extent.width;
        info.height = extent.height;
        info.layers = 1;
        return vkCreateFramebuffer(m_context.device, &info, nullptr, &framebuffer);
    }

    VkResult FullscreenEffects::descriptor(VkImageView color, VkImageView depth, VkImageView source2, VkDescriptorSet &set)
    {
        const auto found = std::find_if(m_sets.begin(), m_sets.end(), [color, depth, source2](const SourceSet &entry) {
            return entry.color == color && entry.depth == depth && entry.source2 == source2;
        });
        if (found != m_sets.end())
        {
            set = found->set;
            return VK_SUCCESS;
        }
        if (m_sets.size() == kSourceSets)
            return VK_ERROR_OUT_OF_HOST_MEMORY;

        VkDescriptorSetAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocation.descriptorPool = m_pool;
        allocation.descriptorSetCount = 1;
        allocation.pSetLayouts = &m_setLayout;
        const auto result = vkAllocateDescriptorSets(m_context.device, &allocation, &set);
        if (result != VK_SUCCESS)
            return result;
        // The shader branches by operation. Provide a valid descriptor at each
        // binding even for operations without a depth input.
        const VkDescriptorImageInfo images[] = {
            {m_linear, color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {m_nearest, depth ? depth : color,
             depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {m_linear, source2 ? source2 : color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < std::size(writes); ++i)
        {
            auto &write = writes[i];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = set;
            write.dstBinding = i;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &images[i];
        }
        vkUpdateDescriptorSets(m_context.device, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);
        m_sets.push_back({color, depth, source2, set});
        return VK_SUCCESS;
    }

    VkResult FullscreenEffects::draw(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent, VkImageView source,
                                     const FullscreenParams &params, bool load, FullscreenBlend blend, VkImageView depth, VkImageView source2)
    {
        VkDescriptorSet set = VK_NULL_HANDLE;
        const auto result = descriptor(source, depth, source2, set);
        if (result != VK_SUCCESS)
            return result;

        beginDraw(cmd, output, extent, set, load, blend);
        drawGeometry(cmd, params);
        vkCmdEndRenderPass(cmd);
        return VK_SUCCESS;
    }

    VkResult FullscreenEffects::resolveShadowStencil(VkCommandBuffer cmd, VkImageView placeholder, bool mask, float strength)
    {
        VkDescriptorSet set = VK_NULL_HANDLE;
        const auto result = descriptor(placeholder, VK_NULL_HANDLE, VK_NULL_HANDLE, set);
        if (result != VK_SUCCESS)
            return result;
        const auto pipeline = mask ? m_shadowMask : m_shadowDarken;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &set, 0, nullptr);
        FullscreenParams params;
        params.mode = mask ? FullscreenMode::ShadowMask : FullscreenMode::ShadowDarken;
        params.values[0] = strength;
        drawGeometry(cmd, params);
        return VK_SUCCESS;
    }

    VkResult FullscreenEffects::drawScreenBlur(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent,
                                               VkImageView source, const ScreenBlur &blur)
    {
        if (blur.steps <= 0)
            return VK_SUCCESS;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const auto result = descriptor(source, VK_NULL_HANDLE, VK_NULL_HANDLE, set);
        if (result != VK_SUCCESS)
            return result;

        // GL applies these over the same captured source, in the same order.
        // Keep the destination attached for the full sequence on tile GPUs.
        beginDraw(cmd, output, extent, set, true, FullscreenBlend::Over);
        FullscreenParams params;
        params.mode = FullscreenMode::ScreenBlur;
        const float angle = std::fabs(blur.angle) >= 0.01570796f ? blur.angle : 0.0f;
        for (int i = 0; i < blur.steps; ++i)
        {
            const float f = static_cast<float>(blur.steps - i) / static_cast<float>(blur.steps);
            // Positive clip-space Y points down in Vulkan, reversing GL's
            // rotation and Y translation signs while keeping PS2 pixel units.
            params.values = {(blur.scale - 1.0f) * f + 1.0f, angle * f, blur.dx * f / 256.0f, blur.dy * f / 224.0f};
            params.colour[3] = 1.0f / static_cast<float>(i + 1);
            drawGeometry(cmd, params);
        }
        vkCmdEndRenderPass(cmd);
        return VK_SUCCESS;
    }

    void FullscreenEffects::beginDraw(VkCommandBuffer cmd, VkFramebuffer output, VkExtent2D extent, VkDescriptorSet set,
                                      bool load, FullscreenBlend blend)
    {
        VkRenderPassBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        begin.renderPass = load ? m_loadPass : m_scratchPass;
        begin.framebuffer = output;
        begin.renderArea.extent = extent;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
        const VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelines[static_cast<size_t>(blend)]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &set, 0, nullptr);
    }

    void FullscreenEffects::drawGeometry(VkCommandBuffer cmd, const FullscreenParams &params)
    {
        vkCmdPushConstants(cmd, m_layout, kEffectStages, 0, sizeof(params), &params);
        vkCmdDraw(cmd, params.mode == FullscreenMode::ScreenBlur ? 6 : 3, 1, 0, 0);
    }

    VkExtent2D BloomPass::historyExtent(VkExtent2D scene, BloomQuality quality)
    {
        return quality.gs ? VkExtent2D{64, 64} :
            VkExtent2D{std::max(scene.width / 4u, 1u), std::max(scene.height / 4u, 1u)};
    }

    VkResult BloomPass::prepare(VkExtent2D scene, BloomQuality quality)
    {
        constexpr uint32_t gsSizes[] = {256, 128, 64, 64, 64, 128, 256};
        const size_t count = quality.gs ? std::size(gsSizes) : 3;
        const auto quarter = historyExtent(scene, quality);
        for (size_t i = 0; i < count; ++i)
        {
            const auto extent = quality.gs ? VkExtent2D{gsSizes[i], gsSizes[i]} : quarter;
            // A target can be reused across mode changes, including a slot that
            // used to be a scratch image and is now saved as history.
            if (m_scratch[i] && m_scratch[i]->extent.width == extent.width && m_scratch[i]->extent.height == extent.height)
                continue;
            auto next = std::make_unique<FullscreenTarget>(m_context);
            constexpr auto copyUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            const VkImageUsageFlags usage = i == 2 || i == 4 ? copyUsage : 0;
            const auto result = next->create(m_effects, VK_FORMAT_R8G8B8A8_UNORM, extent, usage);
            if (result != VK_SUCCESS)
                return result;
            m_scratch[i] = std::move(next);
        }
        return VK_SUCCESS;
    }

    VkResult BloomPass::record(VkCommandBuffer cmd, const BloomDestination &scene, const Bloom &bloom,
                               BloomQuality quality, VkImageView previous, const FullscreenTarget *&history)
    {
        using Mode = FullscreenMode;
        VkResult result = VK_SUCCESS;
        const auto render = [&](size_t output, VkImageView source, const FullscreenParams &params = {},
                                VkImageView depth = VK_NULL_HANDLE, VkImageView historySource = VK_NULL_HANDLE) {
            const auto &target = *m_scratch[output];
            if (result == VK_SUCCESS)
                result = m_effects.draw(cmd, target.framebuffer, target.extent, source, params,
                                        false, FullscreenBlend::Replace, depth, historySource);
        };
        const auto view = [&](size_t slot) { return m_scratch[slot]->image.view; };
        const auto mode = [](Mode op, std::array<float, 4> values = {}, std::array<float, 4> colour = {}) {
            FullscreenParams params;
            params.mode = op;
            params.values = values;
            params.colour = colour;
            return params;
        };

        render(0, scene.fallback, mode(quality.gs ? Mode::GsBloomMask : Mode::BloomMask,
                                      {bloom.threshold, bloom.zA, bloom.zB, 0.0f},
                                      {bloom.maskColor[0], bloom.maskColor[1], bloom.maskColor[2], 1.0f}), scene.depth);
        size_t output;
        FullscreenParams composite;
        if (quality.gs)
        {
            render(1, view(0));
            render(2, view(1));
            const bool temporal = bloom.temporal > 0.0f;
            if (temporal)
            {
                render(3, view(2), mode(Mode::GsBloomHistory, {previous ? bloom.temporal : 0.0f, 0, 0, 0}), VK_NULL_HANDLE, previous);
                render(4, view(3), mode(Mode::GsBloomBlur, detail::gsBloomBlurParameters(64.0f, bloom.temporal)));
                history = m_scratch[4].get();
            }
            // The newly reduced GS mask has alpha 0x80 before its temporal blend.
            render(5, view(temporal ? 3 : 2), mode(Mode::GsBloomBlur, detail::gsBloomBlurParameters(128.0f, temporal ? bloom.temporal : 1.0f)));
            render(6, view(5));
            output = 6;
            composite = mode(Mode::GsBloomComposite, {scene.extent.width / 512.0f, scene.extent.height / 448.0f, 0, 0});
        }
        else
        {
            const auto quarter = m_scratch[0]->extent;
            const float scale = scene.extent.width / 512.0f;
            for (int i = 0; i < quality.rounds; ++i)
            {
                const float distance = scale * (1.0f + quality.spread * static_cast<float>(i));
                render(1, view(0), mode(Mode::BloomBlur, {distance / quarter.width, 0, 0, 0}));
                render(0, view(1), mode(Mode::BloomBlur, {0, distance / quarter.height, 0, 0}));
            }
            render(2, view(0), mode(Mode::BloomHistory, {previous ? 1.0f - bloom.temporal : 1.0f, 0, 0, 0}),
                   VK_NULL_HANDLE, previous);
            history = m_scratch[2].get();
            output = 2;
            composite = mode(Mode::BloomComposite);
        }
        std::copy_n(bloom.color, 4, composite.colour.begin());
        if (result == VK_SUCCESS)
            result = m_effects.draw(cmd, scene.output, scene.extent, view(output), composite, true, FullscreenBlend::Add);
        return result;
    }

}
