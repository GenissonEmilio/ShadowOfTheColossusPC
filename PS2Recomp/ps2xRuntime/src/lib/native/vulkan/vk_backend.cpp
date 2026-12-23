#include "vk_backend.h"
#include "vk_alpha_depth.h"
#include "vk_alpha_groups.h"
#include "vk_bloom.h"
#include "vk_color_image.h"
#include "vk_fullscreen_effects.h"
#include "vk_geometry_resources.h"
#include "vk_recorded_draw.h"
#include "vk_screen_color.h"
#include "vk_temporal_history.h"
#include "shaders/native_geometry_layout.h"
#include "shaders/native_geometry_spv.h"
#include "shaders/native_shadow_spv.h"
#include "runtime/ps2_stats.h"

#if defined(__ANDROID__)
#include "vk_android_texture_cache.h"
#include <unistd.h>
#endif

#if defined(PS2X_HAVE_VULKAN)
#include "runtime/native_tuning.h"
#endif
#if defined(PS2X_HAVE_VULKAN) && (defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__)))
#include "vk_desktop_render_worker.h"
#if defined(_WIN32)
#include "runtime/ps2_thread_load.h"
#endif
#define SOTC_DESKTOP_VULKAN_WORKER
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef DrawState
#endif

namespace native_renderer::detail
{
    namespace
    {
        using namespace vulkan;
        using namespace vulkan_shaders;

        constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
        constexpr VkImageUsageFlags kShadowMaskUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        constexpr uint64_t kUnusedFrames = 1800;
#if defined(__ANDROID__)
        uint64_t androidTextureBudget()
        {
            const long pages = sysconf(_SC_PHYS_PAGES), pageBytes = sysconf(_SC_PAGESIZE);
            const uint64_t physicalBytes = pages > 0 && pageBytes > 0 ? static_cast<uint64_t>(pages) * pageBytes : 0;
            return androidTextureCacheBudget(physicalBytes);
        }
#endif
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        constexpr bool kDesktopSkinning = true;
#else
        constexpr bool kDesktopSkinning = false;
#endif

        static_assert(offsetof(SkinVertex, a) == offsetof(Vertex, a));

        struct ImageUsage
        {
            VkImageLayout layout;
            VkPipelineStageFlags stages;
            VkAccessFlags access;
        };
        constexpr ImageUsage kColorAttachment{VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
        constexpr ImageUsage kDepthAttachment{VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
        constexpr ImageUsage kColorSample{VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
        constexpr ImageUsage kDepthSample{VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
        constexpr ImageUsage kTransferSource{VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};

        void transitionImage(VkCommandBuffer cmd, const Image &image, ImageUsage before, ImageUsage after)
        {
            VkImageMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = before.access;
            barrier.dstAccessMask = after.access;
            barrier.oldLayout = before.layout;
            barrier.newLayout = after.layout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image.image;
            barrier.subresourceRange = image.range;
            vkCmdPipelineBarrier(cmd, before.stages, after.stages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }

#if defined(PS2X_HAVE_VULKAN)
        const Tuning &vulkanTuning()
        {
#if defined(SOTC_DESKTOP_VULKAN_WORKER)
            if (const auto *snapshot = DesktopVulkanRenderWorker::frameTuning())
                return *snapshot;
#endif
            return native_renderer::tuning();
        }
#endif

        bool smoothFog()
        {
#if defined(PS2X_HAVE_VULKAN)
            return vulkanTuning().smoothFog;
#else
            const char *value = std::getenv("SOTC_SMOOTH_FOG");
            return !value || std::atoi(value) != 0;
#endif
        }

        bool showBackdrop()
        {
#if defined(PS2X_HAVE_VULKAN)
            return vulkanTuning().skyImage;
#else
            return true;
#endif
        }

        struct Mesh
        {
            BufferSlice vertices, indices;
            uint32_t count = 0;
            uint32_t vertexCount = 0;
            uint64_t used = 0;
            std::optional<AlphaRange> alpha;
            uint32_t skinQwords = 0;
            bool skinned = false;
        };

        struct SkinPalette
        {
            uint32_t offset;
            uint32_t count;
        };

        struct PersistentTextureSets
        {
            explicit PersistentTextureSets(const Context &context) : context(context) {}
            ~PersistentTextureSets()
            {
                if (pool)
                    vkDestroyDescriptorPool(context.device, pool, nullptr);
            }

            static constexpr uint32_t capacity = 4096;
            const Context &context;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            std::array<VkDescriptorSet, capacity> available{};
            uint32_t freeCount = capacity, freshCount = capacity;
        };

        struct Texture : Image
        {
            using Image::Image;
            ~Texture() { releasePersistentSets(); }

            void releasePersistentSets()
            {
                if (!persistentSets)
                    return;
                // Replacements used by a pending submission stay alive until
                // retireGeometry(). The slot can then be rewritten on reuse.
                for (uint32_t clamp = 0; clamp < sets.size(); ++clamp)
                    if (persistentMask & (1u << clamp))
                        persistentSets->available[persistentSets->freeCount++] = sets[clamp];
                persistentSets = nullptr;
            }

            std::array<VkDescriptorSet, 4> sets{};
            TextureAlphaRanges alpha;
            uint64_t descriptorFrame = 0;
            uint64_t used = 0;
            PersistentTextureSets *persistentSets = nullptr;
            uint8_t persistentMask = 0;
        };

        struct TextureUpload
        {
            std::shared_ptr<Texture> texture;
            BufferSlice source;
            std::vector<VkBufferImageCopy> regions;
        };

        struct Target
        {
            explicit Target(const Context &context) : context(context), color(context), depth(context), readback(context) {}
            ~Target()
            {
                if (shadowFramebuffer)
                    vkDestroyFramebuffer(context.device, shadowFramebuffer, nullptr);
                if (glowFramebuffer)
                    vkDestroyFramebuffer(context.device, glowFramebuffer, nullptr);
                if (effectFramebuffer)
                    vkDestroyFramebuffer(context.device, effectFramebuffer, nullptr);
                if (framebuffer)
                    vkDestroyFramebuffer(context.device, framebuffer, nullptr);
                if (depthSample)
                    vkDestroyImageView(context.device, depthSample, nullptr);
            }

            VkImageView sampledDepth() const { return depthSample ? depthSample : depth.view; }

            const Context &context;
            Image color, depth;
            VkImageView depthSample = VK_NULL_HANDLE;
            std::unique_ptr<Image> glow, shadowMask;
            std::array<std::unique_ptr<FullscreenTarget>, 2> shadowSmall;
            std::unique_ptr<ColorImage> blurSnapshot;
            HostBuffer readback;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            VkFramebuffer effectFramebuffer = VK_NULL_HANDLE, glowFramebuffer = VK_NULL_HANDLE;
            VkFramebuffer shadowFramebuffer = VK_NULL_HANDLE;
            bool softShadowsUnavailable = false;
            VkExtent2D extent{};
        };

        enum class Depth : uint8_t { None, Test, Write, Count };
        enum class AlphaDepth : uint8_t { None, PerPrimitive, Prepass };
        enum class GeometryInput : uint8_t { Rigid, Skinned, Shadow };

        using Draw = VulkanRecordedDraw;

        struct PreparedDraw
        {
            const Mesh *mesh;
            uint32_t order;
            bool background, reflectionSource;
            VkPipeline pipeline;
            VkDescriptorSet texture;
            uint32_t uniformOffset;
            AlphaDepth alphaDepth;
            bool shadowVolume = false;
            float shadowStrength = 0.0f;
            size_t alphaGroupFirst = 0, alphaGroupCount = 0;
            uint32_t alphaDrawsSaved = 0;
        };

        struct AlphaProbe
        {
            const Mesh *mesh;
            AlphaRange texels;
            float opacity;
            uint8_t reference;
        };

        struct GeometryBindings
        {
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkBuffer vertex = VK_NULL_HANDLE, index = VK_NULL_HANDLE;
            VkDeviceSize vertexOffset = 0, indexOffset = 0;
            VkDescriptorSet texture = VK_NULL_HANDLE;
        };

        struct AlphaCounters
        {
            unsigned long long mixedDraws = 0, mixedTriangles = 0;
            unsigned long long replayedDraws = 0, depthOnlyCalls = 0;
            unsigned long long passRuns = 0, failRuns = 0, remainingMixed = 0;
            unsigned long long colorCalls = 0;
        };

        struct AlphaProfile
        {
            bool probePrimitives = false;
            bool sampleDrawPrep = false;
#if defined(_WIN32)
            bool sampleCpuCycles = false;
            uint64_t recordCycles = 0, submitCycles = 0, threadId = 0;

            uint64_t threadCycles() const
            {
                ULONG64 cycles = 0;
                return sampleCpuCycles && QueryThreadCycleTime(GetCurrentThread(), &cycles) ? cycles : 0;
            }

            uint64_t elapsedCycles(uint64_t start) const
            {
                const auto end = start ? threadCycles() : 0;
                return end >= start ? end - start : 0;
            }
#endif
            struct HostStage
            {
                uint64_t us = 0;
#if defined(_WIN32)
                uint64_t cycles = 0;
#endif
            } geometryFence, retireCleanup, submitEndCommandBuffer, submitResetFences, submitQueueMutex;

            template <typename Operation>
            decltype(auto) measureHostStage(HostStage &stage, Operation operation) const
            {
                struct Sample
                {
#if defined(_WIN32)
                    const AlphaProfile &profile;
#endif
                    HostStage &stage;
#if defined(_WIN32)
                    const uint64_t cycles = profile.threadCycles();
#endif
                    const uint64_t start = ps2_stats::nowUs();

                    ~Sample()
                    {
                        stage.us = ps2_stats::nowUs() - start;
#if defined(_WIN32)
                        stage.cycles = profile.elapsedCycles(cycles);
#endif
                    }
                } sample{
#if defined(_WIN32)
                    *this,
#endif
                    stage};
                return operation();
            }

            struct DrawPrep
            {
                unsigned long long samples = 0, draws = 0, groupCalls = 0, cachedGroupCalls = 0, triangles = 0;
                unsigned long long setupUs = 0, groupUs = 0, uniformUs = 0;
            } drawPrep;
            struct TextureUploads
            {
                unsigned long long firstUs = 0, vblank = 0, vif1 = 0;
                unsigned long long count = 0, bytes = 0;
                unsigned long long imageUs = 0, stagingUs = 0, copyUs = 0, alphaUs = 0;
            } textureUploads;
            struct Retirement
            {
                unsigned long long historyUs = 0, submittedUploadsUs = 0, frameMeshesUs = 0;
                unsigned long long replacedMeshesUs = 0, deferTexturesUs = 0, replacedTexturesUs = 0;
                unsigned long long submittedUploads = 0, frameMeshes = 0, replacedMeshes = 0;
                unsigned long long deferredTextures = 0, replacedTextures = 0;
                bool historyCommitted = false;
            } retirement;

            std::vector<AlphaProbe> probes;
            std::array<AlphaCounters, 2> counters{};
            uint64_t time = 0, vblank = 0, submission = 0;
            bool geometryFenceWaited = false;
            uint64_t prepareUs = 0, prepareDrawsUs = 0, recordUs = 0, submitUs = 0;
            uint64_t retireUs = 0, evictUs = 0, stagingFlushUs = 0, recordSetupUs = 0;
            unsigned long long evictedMeshes = 0, evictedTextures = 0, pendingTextureBytes = 0, releaseTexturesUs = 0;
            uint64_t submitEndResetUs = 0, submitQueueWaitUs = 0, submitDriverUs = 0;
            uint64_t submitDriverBeginUs = 0;
            uint64_t sortUs = 0;
            uint64_t alphaDrawsSaved = 0;
            uint64_t textureSetHits = 0, textureSetWrites = 0, textureSetRecycled = 0, transientTextureSetWrites = 0;
            uint64_t pipelineBindsSkipped = 0, vertexBindsSkipped = 0, indexBindsSkipped = 0, textureRebindsSkipped = 0;

            void begin()
            {
                probes.clear();
                counters = {};
                drawPrep = {};
                retirement = {};
                time = ps2_stats::nowUs();
                vblank = ps2_stats::vblanks.load(std::memory_order_relaxed);
                submission = ps2_stats::vif1Chains.load(std::memory_order_relaxed);
                geometryFenceWaited = false;
                geometryFence = retireCleanup = submitEndCommandBuffer = submitResetFences = submitQueueMutex = {};
                prepareUs = prepareDrawsUs = recordUs = submitUs = alphaDrawsSaved = 0;
                retireUs = evictUs = stagingFlushUs = recordSetupUs = 0;
                evictedMeshes = evictedTextures = pendingTextureBytes = releaseTexturesUs = 0;
                submitEndResetUs = submitQueueWaitUs = submitDriverUs = 0;
                submitDriverBeginUs = 0;
#if defined(_WIN32)
                recordCycles = submitCycles = 0;
                if (sampleCpuCycles && !threadId)
                    threadId = GetCurrentThreadId();
#endif
                sortUs = 0;
                textureSetHits = textureSetWrites = textureSetRecycled = transientTextureSetWrites = 0;
                pipelineBindsSkipped = vertexBindsSkipped = indexBindsSkipped = textureRebindsSkipped = 0;
            }

            void report(uint64_t frame, bool submitted)
            {
                // Estimate runs after recording and submission so scanning the
                // CPU-side mesh bytes does not inflate either measured stage.
                const uint64_t start = ps2_stats::nowUs();
                for (const auto &probe : probes)
                {
                    const auto &mesh = *probe.mesh;
                    auto &counts = counters[mesh.skinned];
                    ++counts.mixedDraws;
                    counts.mixedTriangles += mesh.count / 3u;
                    const auto *vertices = mesh.vertices.storage->data + mesh.vertices.offset;
                    const auto *indices = mesh.indices.storage ? mesh.indices.storage->data + mesh.indices.offset : nullptr;
                    const size_t stride = mesh.skinned ? sizeof(SkinVertex) : sizeof(Vertex);
                    auto previous = FramebufferAlphaTest::Mixed;
                    for (uint32_t first = 0; first < mesh.count; first += 3)
                    {
                        AlphaRange range;
                        for (uint32_t i = first; i < first + 3; ++i)
                        {
                            uint32_t index = i;
                            if (indices)
                                std::memcpy(&index, indices + size_t(i) * sizeof(index), sizeof(index));
                            range.include(vertices[size_t(index) * stride + offsetof(Vertex, a)]);
                        }
                        const auto kind = classifyFramebufferAlpha(range, probe.texels, probe.opacity, probe.reference);
                        if (kind == FramebufferAlphaTest::Mixed)
                            ++counts.remainingMixed;
                        else if (kind != previous)
                        {
                            if (kind == FramebufferAlphaTest::AllPass)
                                ++counts.passRuns;
                            else
                                ++counts.failRuns;
                        }
                        previous = kind;
                    }
                }
                const auto &rigid = counters[0];
                const auto &skinned = counters[1];
                std::fprintf(stderr,
                    "[vulkan-alpha] frame=%llu vblank=%llu vif1=%llu time_us=%llu submitted=%u "
                    "fence_us=%llu prepare_us=%llu prepare_draws_us=%llu record_us=%llu submit_us=%llu estimate_us=%llu "
                    "alpha_draws_saved=%llu texture_set_hits=%llu texture_set_writes=%llu "
                    "texture_set_recycled=%llu transient_texture_set_writes=%llu "
                    "rigid=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu skinned=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu "
                    "pipeline_binds_skipped=%llu vertex_binds_skipped=%llu index_binds_skipped=%llu texture_rebinds_skipped=%llu "
                     "sort_us=%llu texture_upload_first_us=%llu texture_upload_vblank=%llu texture_upload_vif1=%llu "
                     "texture_upload_count=%llu texture_upload_bytes=%llu texture_image_us=%llu texture_staging_us=%llu "
                    "texture_copy_us=%llu texture_alpha_us=%llu draw_prep_sample=%llu draw_prep_draws=%llu "
                    "draw_prep_group_calls=%llu draw_prep_cached_group_calls=%llu draw_prep_triangles=%llu draw_prep_setup_us=%llu "
                    "draw_prep_group_us=%llu draw_prep_uniform_us=%llu "
                    "submit_end_reset_us=%llu submit_queue_wait_us=%llu submit_driver_us=%llu submit_driver_begin_us=%llu"
                    " retire_us=%llu evict_us=%llu staging_flush_us=%llu record_setup_us=%llu"
                    " evicted_meshes=%llu evicted_textures=%llu pending_texture_bytes=%llu release_textures_us=%llu"
#if defined(_WIN32)
                    " render_tid=%llu record_cycles=%llu submit_cycles=%llu"
#endif
                    " geometry_fence_waited=%u retire_cleanup_us=%llu submit_end_command_buffer_us=%llu"
                    " submit_reset_fences_us=%llu submit_queue_mutex_us=%llu"
#if defined(_WIN32)
                    " fence_cycles=%llu retire_cleanup_cycles=%llu submit_end_command_buffer_cycles=%llu"
                    " submit_reset_fences_cycles=%llu submit_queue_mutex_cycles=%llu"
#endif
                    " retire_history_us=%llu retire_history_committed=%u"
                    " retire_submitted_uploads_us=%llu retire_submitted_uploads=%llu"
                    " retire_frame_meshes_us=%llu retire_frame_meshes=%llu"
                    " retire_replaced_meshes_us=%llu retire_replaced_meshes=%llu"
                    " retire_defer_textures_us=%llu retire_deferred_textures=%llu"
                    " retire_replaced_textures_us=%llu retire_replaced_textures=%llu"
                    "\n",
                    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(vblank),
                    static_cast<unsigned long long>(submission), static_cast<unsigned long long>(time), unsigned(submitted),
                    static_cast<unsigned long long>(geometryFence.us), static_cast<unsigned long long>(prepareUs),
                    static_cast<unsigned long long>(prepareDrawsUs), static_cast<unsigned long long>(recordUs),
                    static_cast<unsigned long long>(submitUs), static_cast<unsigned long long>(ps2_stats::nowUs() - start),
                    static_cast<unsigned long long>(alphaDrawsSaved),
                    static_cast<unsigned long long>(textureSetHits), static_cast<unsigned long long>(textureSetWrites),
                    static_cast<unsigned long long>(textureSetRecycled), static_cast<unsigned long long>(transientTextureSetWrites),
                    rigid.mixedDraws, rigid.mixedTriangles, rigid.replayedDraws, rigid.depthOnlyCalls,
                    rigid.passRuns, rigid.failRuns, rigid.remainingMixed, rigid.colorCalls,
                    skinned.mixedDraws, skinned.mixedTriangles, skinned.replayedDraws, skinned.depthOnlyCalls,
                    skinned.passRuns, skinned.failRuns, skinned.remainingMixed, skinned.colorCalls,
                    static_cast<unsigned long long>(pipelineBindsSkipped), static_cast<unsigned long long>(vertexBindsSkipped),
                    static_cast<unsigned long long>(indexBindsSkipped), static_cast<unsigned long long>(textureRebindsSkipped),
                     static_cast<unsigned long long>(sortUs), textureUploads.firstUs, textureUploads.vblank,
                     textureUploads.vif1, textureUploads.count, textureUploads.bytes, textureUploads.imageUs,
                     textureUploads.stagingUs, textureUploads.copyUs, textureUploads.alphaUs,
                    drawPrep.samples, drawPrep.draws, drawPrep.groupCalls, drawPrep.cachedGroupCalls, drawPrep.triangles,
                    drawPrep.setupUs, drawPrep.groupUs, drawPrep.uniformUs,
                    static_cast<unsigned long long>(submitEndResetUs), static_cast<unsigned long long>(submitQueueWaitUs),
                    static_cast<unsigned long long>(submitDriverUs), static_cast<unsigned long long>(submitDriverBeginUs),
                    static_cast<unsigned long long>(retireUs), static_cast<unsigned long long>(evictUs),
                    static_cast<unsigned long long>(stagingFlushUs), static_cast<unsigned long long>(recordSetupUs),
                    evictedMeshes, evictedTextures, pendingTextureBytes, releaseTexturesUs
#if defined(_WIN32)
                    , static_cast<unsigned long long>(threadId), static_cast<unsigned long long>(recordCycles),
                    static_cast<unsigned long long>(submitCycles)
#endif
                    , unsigned(geometryFenceWaited), static_cast<unsigned long long>(retireCleanup.us),
                    static_cast<unsigned long long>(submitEndCommandBuffer.us),
                    static_cast<unsigned long long>(submitResetFences.us), static_cast<unsigned long long>(submitQueueMutex.us)
#if defined(_WIN32)
                    , static_cast<unsigned long long>(geometryFence.cycles), static_cast<unsigned long long>(retireCleanup.cycles),
                    static_cast<unsigned long long>(submitEndCommandBuffer.cycles),
                    static_cast<unsigned long long>(submitResetFences.cycles), static_cast<unsigned long long>(submitQueueMutex.cycles)
#endif
                    , retirement.historyUs, unsigned(retirement.historyCommitted),
                    retirement.submittedUploadsUs, retirement.submittedUploads, retirement.frameMeshesUs, retirement.frameMeshes,
                    retirement.replacedMeshesUs, retirement.replacedMeshes, retirement.deferTexturesUs, retirement.deferredTextures,
                    retirement.replacedTexturesUs, retirement.replacedTextures
                );
                // Texture uploads are prepared before endFrame calls begin().
                textureUploads = {};
                probes.clear();
            }
        };

        enum class Diagnostic : uint32_t
        {
            Shadows,
            Skinning, MissingMesh, MissingTexture,
        };

        class VulkanBackend final : public Backend
        {
        public:
            explicit VulkanBackend(std::unique_ptr<FrameSink> sink) : m_sink(std::move(sink)) {}
#if defined(SOTC_DESKTOP_VULKAN_WORKER)
            uint32_t maxTextureDimension() const { return m_context.properties.limits.maxImageDimension2D; }
            bool canUseDesktopWorker() const { return m_sink != nullptr; }
            void failDesktopWorker() { deviceFailed(); }
            bool desktopWorkerFailed() const { return m_deviceFailed; }
#endif
            bool cacheEvictionDue(uint32_t offset = 0) const
            {
                const uint64_t frame = m_frame + offset;
                return frame >= kUnusedFrames && frame % 256 == 0;
            }
            ~VulkanBackend() override;
            bool initialize(const ContextOptions &options, std::string &error);

            bool hasMesh(uint64_t id) override { return m_meshes.find(id) != m_meshes.end(); }
            bool hasTexture(uint64_t id) override { return m_textures.find(id) != m_textures.end(); }
            void uploadMesh(uint64_t id, const Vertex *vertices, uint32_t count, bool perFrame) override;
            Vertex *frameMesh(uint32_t count) override;
            uint32_t *frameMeshIndices(uint32_t count, uint32_t &base) override;
            void commitFrameMesh(uint64_t id, uint32_t count, uint32_t indexCount) override;
            void uploadFrameMesh(uint64_t id, const Vertex *vertices, uint32_t count,
                                 const uint32_t *indices, uint32_t indexCount);
            void cancelFrameMesh() override { m_pendingVertices = m_pendingIndices = 0; }
            bool canSkin() override { return m_skinnedDepthPipeline != VK_NULL_HANDLE; }
            void uploadSkinnedMesh(uint64_t id, const SkinVertex *vertices, uint32_t count,
                                   const uint32_t *indices, uint32_t indexCount) override;
            uint32_t framePalette(const float *qwords, uint32_t count) override;
            void rewriteFramePalette(uint32_t handle, const float *qwords, uint32_t count) override;
            void uploadTexture(uint64_t id, uint32_t width, uint32_t height, const uint8_t *pixels, uint32_t levels) override;
            void draw(uint64_t id, const float clip[16], const DrawState &state, float nearClip) override;
#if defined(SOTC_DESKTOP_VULKAN_WORKER)
            void endFrameWithDraws(std::vector<Draw> &draws, uint32_t width, uint32_t height);
#endif
            void beginFrame() override;
            void endFrame(uint32_t width, uint32_t height) override;
            void holdFrame() override { m_hold = true; }
            void finishFrames() override;
            bool resetStateFrame() override;
            bool captureState(std::vector<uint8_t> &out, std::string &error) const override
            {
                if (m_geometryInFlight || m_deviceFailed)
                {
                    error = "Vulkan rendering must finish before capturing state.";
                    return false;
                }
                return m_history.capture(out, error);
            }
            bool validateState(const std::vector<uint8_t> &data, std::string &error) const override
            {
                return m_history.validate(data, error);
            }
            bool restoreState(const std::vector<uint8_t> &data, std::string &error) override
            {
                if (!retireGeometry())
                {
                    error = "Could not finish Vulkan rendering before restoring state.";
                    return false;
                }
                return m_history.restore(data, error);
            }
            FrameRead readFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t *seen) override
            {
                return m_output.read(rgba, width, height, seen);
            }

            void setFog(const Fog &fog) override { m_fog = fog; }
            void setBloom(const Bloom &bloom) override { m_bloom = bloom; }
            void addScreenBlur(const ScreenBlur &blur) override
            {
                if (blur.steps > 0)
                    m_blurs.push_back(blur);
            }
            void setGlowComposite(const GlowComposite &glow) override { m_glow = glow; }
            void setDepthOfField(const DepthOfField &dof) override { m_dof = dof; }

        private:
            bool check(VkResult result, const char *operation);
            void deviceFailed();
            void diagnose(Diagnostic category, const char *message);
            bool createCommands();
            bool createRenderPasses();
            bool createRenderPass(VkAttachmentLoadOp colorLoad, VkAttachmentLoadOp depthLoad, VkRenderPass &pass,
                                  VkFormat colorFormat = kColorFormat);
            bool createLayouts();
            bool createSamplers();
            bool createPipelines();
            bool createPipeline(VkShaderModule vertex, VkShaderModule fragment, Depth depth, Blend blend,
                                bool color, VkPipeline &pipeline, GeometryInput input = GeometryInput::Rigid);
            bool createTarget(VkExtent2D extent);
            bool createGeometryFramebuffer(VkImageView color, VkImageView depth, VkExtent2D extent,
                                           VkFramebuffer &framebuffer, VkRenderPass pass = VK_NULL_HANDLE);
            bool prepareEffects();
            bool prepareScreenEffects();
            bool prepareShadows();
            VkImageAspectFlags depthAspects() const
            {
                return m_hasStencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
            }
            bool fogActive() const { return m_fog.enabled && m_fog.width > 0.0f; }
            bool dofActive() const { return m_dof.enabled && m_dof.slices > 0; }
            void beginGeometry(VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D extent, float alpha, const float *clearRgb = nullptr);
            void recordReflection();
            bool recordBackdrop();
            bool recordDepthFog();
            bool recordDepthOfField();
            bool recordGlow();
            bool recordSoftShadows();
            bool recordBloom();
            bool recordScreenBlur(const ScreenBlur &blur);
            void useDepthForSampling(bool sampling);
            bool ensureUniformStorage(size_t slots);
            bool uploadSkinPalettes();
            VkResult createTexturePool(uint32_t capacity, VkDescriptorPool &pool);
            bool ensureTexturePool(size_t sets);
            bool initializePersistentTextureSets();
            bool queueTexture(std::shared_ptr<Texture> texture, VkExtent2D extent, const uint8_t *pixels, uint32_t levels);
            void recordUploads();
            bool submitCommands();
            bool retireGeometry(AlphaProfile *profile = nullptr);
            void initializeGeometryTimestamps();
            void reportGeometryTimestamps();
            bool makeMesh(Mesh &mesh, HostArena &arena, const void *vertices, uint32_t count,
                          const uint32_t *indices, uint32_t indexCount, size_t stride = sizeof(Vertex));
            bool skipEffectDraw(const DrawState &state);
            bool prepareDraws();
            bool textureSet(Texture &texture, uint32_t clamp, VkDescriptorSet &set);
            bool writeTextureSet(VkImageView view, uint32_t clamp, VkDescriptorSet &set);
            void updateTextureSet(VkImageView view, uint32_t clamp, VkDescriptorSet set);
            void writeUniform(const Draw &draw, uint32_t offset, uint32_t textureMode, uint32_t alphaMode, uint32_t paletteOffset);
            bool recordFrame();
            void drawPrepared(const PreparedDraw &draw, bool useBackground, GeometryBindings &bindings);
            void publishReadback();
            void clearRecording();
            void evictUnused();
            void releaseCachedTexture(std::shared_ptr<Texture> &texture);
#if defined(__ANDROID__)
            void trimTextureCache();
#endif
            void deferTextureRelease(std::shared_ptr<Texture> &texture);
            void releaseDeferredTextures(size_t limit);

            Context m_context;
            FullscreenEffects m_effects{m_context};
            BloomPass m_bloomPass{m_context, m_effects};
            BloomQuality m_bloomQuality{};
            ScreenColor m_screenColor{m_context};
            TemporalHistory m_history{m_context};
            std::unique_ptr<FrameSink> m_sink;
            VkFormat m_depthFormat = VK_FORMAT_UNDEFINED;
            VkFormat m_shadowMaskFormat = kColorFormat;
            bool m_hasStencil = false;
            VkCommandPool m_commandPool = VK_NULL_HANDLE;
            VkCommandBuffer m_cmd = VK_NULL_HANDLE;
            VkFence m_finished = VK_NULL_HANDLE;
            VkQueryPool m_geometryTimestamps = VK_NULL_HANDLE;
            uint64_t m_timestampFrame = 0, m_timestampMask = 0;
            bool m_geometryInFlight = false;
            bool m_commitHistory = false, m_commitBloom = false, m_commitGsBloom = false;
            VkRenderPass m_renderPass = VK_NULL_HANDLE, m_resumePass = VK_NULL_HANDLE, m_glowPass = VK_NULL_HANDLE;
            VkRenderPass m_shadowMaskPass = VK_NULL_HANDLE;
            std::array<VkDescriptorSetLayout, 2> m_setLayouts{};
            VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
            using GeometryPipelines = std::array<std::array<VkPipeline, static_cast<size_t>(Depth::Count)>, 4>;
            GeometryPipelines m_pipelines{}, m_skinnedPipelines{};
            VkPipeline m_depthPipeline = VK_NULL_HANDLE, m_shadowPipeline = VK_NULL_HANDLE, m_skinnedDepthPipeline = VK_NULL_HANDLE;
            std::array<VkSampler, 4> m_samplers{};
            VkDescriptorPool m_uniformPool = VK_NULL_HANDLE, m_texturePool = VK_NULL_HANDLE;
            std::array<VkDescriptorSet, 2> m_uniformSets{};
            uint32_t m_textureSetCapacity = 0;
            uint64_t m_transientTextureFrame = 0;
            VkDeviceSize m_uniformStride = 0;
            std::unique_ptr<HostBuffer> m_uniforms;
            std::unique_ptr<HostBuffer> m_skinPaletteBuffer;
            std::vector<SkinPalette> m_skinPalettes;
            std::vector<float> m_skinColumns;

            HostArena m_staticArena{m_context, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                (kDesktopSkinning ? VkBufferUsageFlags{VK_BUFFER_USAGE_INDEX_BUFFER_BIT} : 0u)};
            HostArena m_frameArena{m_context, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
            HostArena m_uploadArena{m_context, VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
            std::unordered_map<uint64_t, Mesh> m_meshes, m_frameMeshes;
            // Declared before all texture owners so their slots can be returned during teardown.
            std::unique_ptr<PersistentTextureSets> m_persistentTextureSets;
            // Only resources already detached from the caches may enter this
            // queue. Keep their allocations bounded across sweeps.
            static constexpr VkDeviceSize kDeferredTextureBytes = 32u * 1024u * 1024u;
            std::array<std::shared_ptr<Texture>, 64> m_deferredTextures;
            size_t m_deferredTextureHead = 0, m_deferredTextureCount = 0;
            VkDeviceSize m_deferredTextureBytes = 0;
            bool m_deferTextureRelease = false;
            std::unordered_map<uint64_t, std::shared_ptr<Texture>> m_textures;
#if defined(__ANDROID__)
            AndroidTextureCache m_androidTextureCache{androidTextureBudget()};
#endif
            std::shared_ptr<Texture> m_white;
            std::vector<TextureUpload> m_uploads;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            std::vector<VkImageMemoryBarrier> m_uploadBarriers;
            bool m_batchUploadBarriers = false;
#endif
            // The guest prepares the next frame while the previous draw is on
            // the GPU. Keep replaced resources and staging pages until its fence.
            std::vector<TextureUpload> m_submittedUploads;
            std::unordered_map<uint64_t, Mesh> m_submittedFrameMeshes;
            std::vector<Mesh> m_replacedMeshes;
            std::vector<std::shared_ptr<Texture>> m_replacedTextures;
            std::vector<Vertex> m_vertexScratch;
            std::vector<uint32_t> m_indexScratch;
            uint32_t m_pendingVertices = 0, m_pendingIndices = 0;

            bool m_backdropPass = false;
            std::unique_ptr<Target> m_target, m_backdrop, m_reflection;
            std::unique_ptr<FullscreenTarget> m_backgroundSmall, m_dofSmall, m_dofHalf, m_dofQuarter;
            std::array<std::unique_ptr<FullscreenTarget>, 4> m_glowSmall;
            std::vector<Draw> m_draws;
            std::vector<const Draw *> m_drawOrder;
            std::vector<PreparedDraw> m_prepared;
            std::vector<AlphaGroup> m_alphaGroups;
            std::unique_ptr<AlphaProfile> m_alphaProfile;
            bool m_pairAlphaPhases = false, m_groupAlphaPhases = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            bool m_cacheGeometryBindings = false;
            bool m_alphaStrips = false;
            bool m_bindVertexPages = false;
            bool m_bucketDrawOrder = false;
#else
            static constexpr bool m_bindVertexPages = false;
            static constexpr bool m_alphaStrips = false;
            static constexpr bool m_bucketDrawOrder = false;
#endif
            FrameOutput m_output;
            std::vector<uint8_t> m_readbackScratch;
            Fog m_fog{};
            Bloom m_bloom{};
            std::vector<ScreenBlur> m_blurs;
            GlowComposite m_glow{};
            DepthOfField m_dof{};
            uint32_t m_softShadowOrder = 0;
            float m_softShadowStrength = 0.0f;
            ScreenCopyPlan m_copyPlan{false, 0.0f, 0.0f, 0.0f};
            uint64_t m_frame = 1;
            uint32_t m_diagnostics = 0;
            bool m_hold = false, m_skipNext = false, m_deviceFailed = false;
            std::string m_error;
        };

        VulkanBackend::~VulkanBackend()
        {
            const VkDevice device = m_context.device;
            if (!device)
                return;

            m_context.waitIdle();
            m_sink.reset();
            m_target.reset();
            m_backdrop.reset();
            m_reflection.reset();
            if (m_texturePool)
                vkDestroyDescriptorPool(device, m_texturePool, nullptr);
            if (m_uniformPool)
                vkDestroyDescriptorPool(device, m_uniformPool, nullptr);
            for (auto sampler : m_samplers)
                if (sampler)
                    vkDestroySampler(device, sampler, nullptr);
            for (const auto *pipelines : {&m_pipelines, &m_skinnedPipelines})
                for (const auto &group : *pipelines)
                    for (auto pipeline : group)
                        if (pipeline)
                            vkDestroyPipeline(device, pipeline, nullptr);
            if (m_shadowPipeline)
                vkDestroyPipeline(device, m_shadowPipeline, nullptr);
            if (m_depthPipeline)
                vkDestroyPipeline(device, m_depthPipeline, nullptr);
            if (m_skinnedDepthPipeline)
                vkDestroyPipeline(device, m_skinnedDepthPipeline, nullptr);
            if (m_pipelineLayout)
                vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
            for (auto layout : m_setLayouts)
                if (layout)
                    vkDestroyDescriptorSetLayout(device, layout, nullptr);
            if (m_shadowMaskPass && m_shadowMaskPass != m_glowPass)
                vkDestroyRenderPass(device, m_shadowMaskPass, nullptr);
            if (m_glowPass)
                vkDestroyRenderPass(device, m_glowPass, nullptr);
            if (m_resumePass)
                vkDestroyRenderPass(device, m_resumePass, nullptr);
            if (m_renderPass)
                vkDestroyRenderPass(device, m_renderPass, nullptr);
            if (m_finished)
                vkDestroyFence(device, m_finished, nullptr);
            if (m_geometryTimestamps)
                vkDestroyQueryPool(device, m_geometryTimestamps, nullptr);
            if (m_commandPool)
                vkDestroyCommandPool(device, m_commandPool, nullptr);
        }

        bool VulkanBackend::check(VkResult result, const char *operation)
        {
            if (result == VK_SUCCESS)
                return true;
            if (result == VK_ERROR_DEVICE_LOST)
                deviceFailed();
            m_error = std::string(operation) + " failed (VkResult " + std::to_string(result) + ")";
            std::fprintf(stderr, "[vulkan] %s\n", m_error.c_str());
            return false;
        }

        void VulkanBackend::deviceFailed()
        {
            if (!std::exchange(m_deviceFailed, true) && m_sink)
                m_sink->deviceFailed();
        }

        void VulkanBackend::diagnose(Diagnostic category, const char *message)
        {
            const uint32_t flag = 1u << static_cast<uint32_t>(category);
            if (!(m_diagnostics & flag))
            {
                m_diagnostics |= flag;
                std::fprintf(stderr, "[vulkan] geometry prototype: %s\n", message);
            }
        }

        bool VulkanBackend::initialize(const ContextOptions &options, std::string &error)
        {
            if (!m_context.initialize(options, error))
                return false;
#if defined(PS2X_HAVE_VULKAN)
            {
                const auto &limits = m_context.properties.limits;
                native_renderer::detail::setRenderTargetLimit(std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth,
                                                                        limits.maxFramebufferHeight, limits.maxViewportDimensions[0],
                                                                        limits.maxViewportDimensions[1]}));
            }
#endif

            const VkFormatFeatureFlags colorFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if (!m_context.supportsFormat(kColorFormat, VK_IMAGE_TILING_OPTIMAL, colorFeatures))
            {
                error = "Vulkan geometry requires sampled and blendable RGBA8_UNORM images with linear filtering.";
                return false;
            }
            constexpr auto depthFeatures = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            const auto chooseDepth = [&](std::initializer_list<VkFormat> formats) {
                for (const auto format : formats)
                    if (m_context.supportsFormat(format, VK_IMAGE_TILING_OPTIMAL, depthFeatures))
                    {
                        m_depthFormat = format;
                        return true;
                    }
                return false;
            };
#if defined(__ANDROID__)
            // The volume shader relies on depth clamp to keep the stencil
            // volume closed when its geometry crosses a depth plane.
            if (m_context.features.depthClamp)
            {
                constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                for (const VkFormat format : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT})
                {
                    if (!m_context.supportsFormat(format, VK_IMAGE_TILING_OPTIMAL, depthFeatures))
                        continue;
                    VkImageFormatProperties image{};
                    if (vkGetPhysicalDeviceImageFormatProperties(m_context.physicalDevice, format, VK_IMAGE_TYPE_2D,
                            VK_IMAGE_TILING_OPTIMAL, usage, 0, &image) != VK_SUCCESS ||
                        !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
                        continue;
                    m_depthFormat = format;
                    m_hasStencil = true;
                    break;
                }
            }
#else
            m_hasStencil = chooseDepth({VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT});
#endif
            if (!m_hasStencil)
                chooseDepth({VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D16_UNORM});
            if (m_depthFormat == VK_FORMAT_UNDEFINED)
            {
                error = "Vulkan geometry could not find a sampleable depth attachment format.";
                return false;
            }

            const VkDeviceSize alignment = m_context.properties.limits.minUniformBufferOffsetAlignment;
            m_uniformStride = (sizeof(GeometryUniforms) + alignment - 1) & ~(alignment - 1);
            const uint8_t white[] = {255, 255, 255, 128};
            m_white = std::make_shared<Texture>(m_context);
            if (!createCommands() || !createRenderPasses() || !createLayouts() || !createSamplers() || !createPipelines() ||
                !check(m_effects.initialize(kColorFormat, m_shadowMaskPass, m_hasStencil ? m_renderPass : VK_NULL_HANDLE),
                       "create fullscreen effects") ||
                !queueTexture(m_white, {1, 1}, white, 1))
            {
                error = m_error;
                return false;
            }

            if (m_sink && !m_sink->initialize(m_context, error))
                return false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            if (m_sink)
            {
                const char *defer = std::getenv("SOTC_VULKAN_DEFER_TEXTURE_RELEASE");
                m_deferTextureRelease = defer && std::strcmp(defer, "1") == 0;
                if (m_deferTextureRelease)
                    std::fputs("[vulkan] bounded deferred texture release enabled\n", stderr);
            }
            if (const char *profileGpu = std::getenv("SOTC_VULKAN_GEOMETRY_TIMESTAMPS"); profileGpu && std::strcmp(profileGpu, "1") == 0)
                initializeGeometryTimestamps();
            if (const char *pages = std::getenv("SOTC_VULKAN_VERTEX_PAGES"); pages && std::strcmp(pages, "1") == 0)
            {
                m_bindVertexPages = true;
                std::fputs("[vulkan] vertex page bindings enabled\n", stderr);
            }
            if (const char *cache = std::getenv("SOTC_VULKAN_CACHED_MESH_MEMORY"); cache && std::strcmp(cache, "1") == 0)
            {
                m_staticArena.preferCachedReads();
                m_frameArena.preferCachedReads();
                std::fputs("[vulkan] CPU-cached mesh memory preferred\n", stderr);
            }
            if (const char *reuse = std::getenv("SOTC_VULKAN_REUSE_PAGES"); reuse && std::strcmp(reuse, "1") == 0)
            {
                m_frameArena.keepRetiredPages();
                m_uploadArena.keepRetiredPages();
                std::fputs("[vulkan] transient buffer page reuse enabled\n", stderr);
            }
            if (const char *cache = std::getenv("SOTC_VULKAN_TEXTURE_SET_CACHE");
                cache && std::strcmp(cache, "1") == 0 && !initializePersistentTextureSets())
            {
                error = m_error;
                return false;
            }
            if (const char *cache = std::getenv("SOTC_VULKAN_BIND_CACHE"); cache && std::strcmp(cache, "1") == 0)
            {
                m_cacheGeometryBindings = true;
                std::fputs("[vulkan] geometry binding cache enabled\n", stderr);
            }
            if (const char *order = std::getenv("SOTC_VULKAN_DRAW_ORDER"); order && std::strcmp(order, "1") == 0)
            {
                m_bucketDrawOrder = true;
                std::fputs("[vulkan] stable draw buckets enabled\n", stderr);
            }
            if (const char *batch = std::getenv("SOTC_VULKAN_UPLOAD_BATCH"); batch && std::strcmp(batch, "1") == 0)
            {
                m_batchUploadBarriers = true;
                std::fputs("[vulkan] batched texture uploads enabled\n", stderr);
            }
            if (const char *group = std::getenv("SOTC_VULKAN_ALPHA_GROUPS"); group && std::strcmp(group, "1") == 0)
            {
                m_groupAlphaPhases = true;
                std::fputs("[vulkan] FB_ONLY disjoint alpha groups enabled\n", stderr);
            }
            if (const char *strips = std::getenv("SOTC_VULKAN_ALPHA_STRIPS"); strips && std::strcmp(strips, "1") == 0)
            {
                m_alphaStrips = m_groupAlphaPhases = true;
                std::fputs("[vulkan] FB_ONLY strip boundary detection enabled\n", stderr);
            }
            if (const char *pair = std::getenv("SOTC_VULKAN_ALPHA_PAIR"); pair && std::strcmp(pair, "1") == 0)
                m_pairAlphaPhases = true;
            m_pairAlphaPhases = m_pairAlphaPhases || m_groupAlphaPhases;
            if (m_pairAlphaPhases)
            {
                std::fputs("[vulkan] FB_ONLY alpha phase pairing enabled\n", stderr);
            }
            const char *profile = std::getenv("SOTC_VULKAN_ALPHA_PROFILE");
            const char *productionProfile = std::getenv("SOTC_VULKAN_PRODUCTION_PROFILE");
            const char *drawPrepProfile = std::getenv("SOTC_VULKAN_DRAW_PREP_PROFILE");
            const bool probePrimitives = profile && std::strcmp(profile, "1") == 0;
            const bool timeProduction = productionProfile && std::strcmp(productionProfile, "1") == 0;
            const bool sampleDrawPrep = drawPrepProfile && std::strcmp(drawPrepProfile, "1") == 0;
#if defined(_WIN32)
            const char *cpuProfile = std::getenv("SOTC_VULKAN_CPU_CYCLES");
            const bool sampleCpuCycles = cpuProfile && std::strcmp(cpuProfile, "1") == 0;
#else
            constexpr bool sampleCpuCycles = false;
#endif
            if (probePrimitives || timeProduction || sampleDrawPrep || sampleCpuCycles)
            {
                m_alphaProfile = std::make_unique<AlphaProfile>();
                m_alphaProfile->probePrimitives = probePrimitives;
                m_alphaProfile->sampleDrawPrep = sampleDrawPrep;
                if (timeProduction)
                    std::fputs("[vulkan] production stage profile enabled\n", stderr);
                if (sampleDrawPrep)
                    std::fputs("[vulkan] draw preparation sampling enabled\n", stderr);
#if defined(_WIN32)
                m_alphaProfile->sampleCpuCycles = sampleCpuCycles;
                if (sampleCpuCycles)
                    std::fputs("[vulkan] Windows render thread cycle profile enabled\n", stderr);
#endif
                if (probePrimitives)
                    std::fputs("[vulkan-alpha] counters=logical_mixed_draws,logical_mixed_triangles,recorded_draw_instances,"
                               "recorded_depth_only_calls,predicted_pass_runs,predicted_fail_runs,predicted_mixed_triangles,"
                               "recorded_color_calls\n", stderr);
            }
#endif
            std::fprintf(stderr, "[vulkan] geometry prototype on %s (%s)\n", m_context.deviceDescription().c_str(),
                         m_sink ? "GPU frame sink" : "offscreen diagnostic readback");
            return true;
        }

        bool VulkanBackend::createCommands()
        {
            VkCommandPoolCreateInfo pool{};
            pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            pool.queueFamilyIndex = m_context.graphicsQueueFamily;
            if (!check(vkCreateCommandPool(m_context.device, &pool, nullptr, &m_commandPool), "create geometry command pool"))
                return false;

            VkCommandBufferAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocation.commandPool = m_commandPool;
            allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocation.commandBufferCount = 1;
            VkFenceCreateInfo fence{};
            fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            return check(vkAllocateCommandBuffers(m_context.device, &allocation, &m_cmd), "allocate geometry command buffer") &&
                check(vkCreateFence(m_context.device, &fence, nullptr, &m_finished), "create geometry fence");
        }

        bool VulkanBackend::createRenderPasses()
        {
            if (!createRenderPass(VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, m_renderPass) ||
                !createRenderPass(VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, m_resumePass) ||
                !createRenderPass(VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, m_glowPass))
                return false;
            if (!m_hasStencil)
                return true;

#if defined(__ANDROID__)
            // Shadow reduction samples the resolved stencil from the red channel.
            constexpr auto format = VK_FORMAT_R8_UNORM;
            constexpr auto features = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            VkImageFormatProperties image{};
            const auto &limits = m_context.properties.limits;
            if (m_context.supportsFormat(format, VK_IMAGE_TILING_OPTIMAL, features) &&
                vkGetPhysicalDeviceImageFormatProperties(m_context.physicalDevice, format, VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL, kShadowMaskUsage, 0, &image) == VK_SUCCESS &&
                (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
                image.maxExtent.width >= std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth,
                                                   limits.maxViewportDimensions[0]}) &&
                image.maxExtent.height >= std::min({limits.maxImageDimension2D, limits.maxFramebufferHeight,
                                                    limits.maxViewportDimensions[1]}))
            {
                m_shadowMaskFormat = format;
                return createRenderPass(VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, m_shadowMaskPass, format);
            }
#endif
            m_shadowMaskPass = m_glowPass;
            return true;
        }

        bool VulkanBackend::createRenderPass(VkAttachmentLoadOp colorLoad, VkAttachmentLoadOp depthLoad,
                                             VkRenderPass &pass, VkFormat colorFormat)
        {
            std::array<VkAttachmentDescription, 2> attachments{};
            auto &color = attachments[0];
            color.format = colorFormat;
            color.samples = VK_SAMPLE_COUNT_1_BIT;
            color.loadOp = colorLoad;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            color.initialLayout = colorLoad == VK_ATTACHMENT_LOAD_OP_LOAD ?
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            auto &depth = attachments[1];
            depth = color;
            depth.format = m_depthFormat;
            depth.loadOp = depthLoad;
            if (m_hasStencil)
            {
                depth.stencilLoadOp = depthLoad;
                depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
            }
            depth.initialLayout = depthLoad == VK_ATTACHMENT_LOAD_OP_LOAD ?
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

            const VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            const VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;
            subpass.pDepthStencilAttachment = &depthRef;

            constexpr auto depthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            constexpr auto attachmentStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | depthStages;
            constexpr auto attachmentAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            const VkSubpassDependency dependencies[] = {
                {VK_SUBPASS_EXTERNAL, 0, attachmentStages | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 attachmentStages, attachmentAccess | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, attachmentAccess, 0},
                {0, VK_SUBPASS_EXTERNAL, attachmentStages, attachmentStages | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 attachmentAccess, attachmentAccess | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, 0},
            };

            VkRenderPassCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
            info.attachmentCount = static_cast<uint32_t>(attachments.size());
            info.pAttachments = attachments.data();
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = static_cast<uint32_t>(std::size(dependencies));
            info.pDependencies = dependencies;
            return check(vkCreateRenderPass(m_context.device, &info, nullptr, &pass), "create geometry render pass");
        }

        bool VulkanBackend::createLayouts()
        {
            constexpr auto samplerType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            constexpr auto uniformType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            const VkDescriptorSetLayoutBinding bindings[] = {
                {0, samplerType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {0, uniformType, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {1, samplerType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            };
            for (size_t i = 0; i < m_setLayouts.size(); ++i)
            {
                VkDescriptorSetLayoutCreateInfo layout{};
                layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
                layout.bindingCount = i == 0 ? 1u : (kDesktopSkinning ? 3u : 2u);
                layout.pBindings = &bindings[i];
                if (!check(vkCreateDescriptorSetLayout(m_context.device, &layout, nullptr, &m_setLayouts[i]), "create geometry descriptor layout"))
                    return false;
            }

            VkPipelineLayoutCreateInfo pipeline{};
            pipeline.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            pipeline.setLayoutCount = static_cast<uint32_t>(m_setLayouts.size());
            pipeline.pSetLayouts = m_setLayouts.data();
            if (!check(vkCreatePipelineLayout(m_context.device, &pipeline, nullptr, &m_pipelineLayout), "create geometry pipeline layout"))
                return false;

            const VkDescriptorPoolSize uniformPoolSizes[] = {{uniformType, 2}, {samplerType, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
            VkDescriptorPoolCreateInfo pool{};
            pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pool.maxSets = 2;
            pool.poolSizeCount = kDesktopSkinning ? 3u : 2u;
            pool.pPoolSizes = uniformPoolSizes;
            if (!check(vkCreateDescriptorPool(m_context.device, &pool, nullptr, &m_uniformPool), "create geometry uniform pool"))
                return false;

            VkDescriptorSetAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            allocation.descriptorPool = m_uniformPool;
            const VkDescriptorSetLayout layouts[] = {m_setLayouts[1], m_setLayouts[1]};
            allocation.descriptorSetCount = static_cast<uint32_t>(std::size(layouts));
            allocation.pSetLayouts = layouts;
            return check(vkAllocateDescriptorSets(m_context.device, &allocation, m_uniformSets.data()), "allocate geometry uniform sets");
        }

        bool VulkanBackend::createSamplers()
        {
            for (uint32_t clamp = 0; clamp < m_samplers.size(); ++clamp)
            {
                VkSamplerCreateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
                info.magFilter = VK_FILTER_LINEAR;
                info.minFilter = VK_FILTER_LINEAR;
                info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
                info.addressModeU = (clamp & 1u) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
                info.addressModeV = (clamp & 2u) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
                info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                info.maxLod = VK_LOD_CLAMP_NONE;
                if (!check(vkCreateSampler(m_context.device, &info, nullptr, &m_samplers[clamp]), "create geometry sampler"))
                    return false;
            }
            return true;
        }

        bool VulkanBackend::createPipelines()
        {
            const auto module = [this](const uint32_t *words, size_t bytes, VkShaderModule &target) {
                VkShaderModuleCreateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
                info.codeSize = bytes;
                info.pCode = words;
                return check(vkCreateShaderModule(m_context.device, &info, nullptr, &target), "create geometry shader module");
            };
            VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
            const auto geometry = [&](VkShaderModule shader, GeometryInput input, GeometryPipelines &pipelines, VkPipeline &depthOnly) {
                for (size_t blend = 0; blend < pipelines.size(); ++blend)
                    for (size_t depth = 0; depth < pipelines[blend].size(); ++depth)
                        if (!createPipeline(shader, fragment, static_cast<Depth>(depth), static_cast<Blend>(blend),
                                            true, pipelines[blend][depth], input))
                            return false;
                return createPipeline(shader, fragment, Depth::Write, Blend::Opaque, false, depthOnly, input);
            };
            bool ok = module(kGeometryVertexSpv, sizeof(kGeometryVertexSpv), vertex) &&
                module(kGeometryFragmentSpv, sizeof(kGeometryFragmentSpv), fragment) &&
                geometry(vertex, GeometryInput::Rigid, m_pipelines, m_depthPipeline);
            if (kDesktopSkinning && ok)
            {
                VkShaderModule skinned = VK_NULL_HANDLE;
                if (!module(kSkinnedGeometryVertexSpv, sizeof(kSkinnedGeometryVertexSpv), skinned) ||
                    !geometry(skinned, GeometryInput::Skinned, m_skinnedPipelines, m_skinnedDepthPipeline))
                {
                    m_skinnedDepthPipeline = VK_NULL_HANDLE;
                    diagnose(Diagnostic::Skinning, "GPU skinning pipelines unavailable; using CPU poses");
                    ok = !m_deviceFailed;
                }
                if (skinned)
                    vkDestroyShaderModule(m_context.device, skinned, nullptr);
            }
            if (vertex)
                vkDestroyShaderModule(m_context.device, vertex, nullptr);
            if (fragment)
                vkDestroyShaderModule(m_context.device, fragment, nullptr);
            if (ok && m_hasStencil)
            {
                vertex = fragment = VK_NULL_HANDLE;
                ok = module(kShadowVertexSpv, sizeof(kShadowVertexSpv), vertex) &&
                     module(kShadowFragmentSpv, sizeof(kShadowFragmentSpv), fragment) &&
                     createPipeline(vertex, fragment, Depth::Test, Blend::Opaque, false, m_shadowPipeline, GeometryInput::Shadow);
                if (vertex)
                    vkDestroyShaderModule(m_context.device, vertex, nullptr);
                if (fragment)
                    vkDestroyShaderModule(m_context.device, fragment, nullptr);
            }
            return ok;
        }

        bool VulkanBackend::createPipeline(VkShaderModule vertex, VkShaderModule fragment, Depth depth, Blend blend,
                                           bool color, VkPipeline &pipeline, GeometryInput input)
        {
            const bool shadowVolume = input == GeometryInput::Shadow;
            const bool skinned = input == GeometryInput::Skinned;
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex;
            stages[0].pName = "main";
            stages[1] = stages[0];
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment;
            const VkBool32 depthOnly = VK_TRUE;
            const VkSpecializationMapEntry depthOnlyEntry{0, 0, sizeof(depthOnly)};
            const VkSpecializationInfo depthOnlySpecialization{1, &depthOnlyEntry, sizeof(depthOnly), &depthOnly};
            if (!color && !shadowVolume)
                stages[1].pSpecializationInfo = &depthOnlySpecialization;

            const auto stride = static_cast<uint32_t>(skinned ? sizeof(SkinVertex) : sizeof(Vertex));
            const VkVertexInputBindingDescription binding{0, stride, VK_VERTEX_INPUT_RATE_VERTEX};
            const VkVertexInputAttributeDescription attributes[] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, x)},
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nx)},
                {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, r)},
                {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
                {4, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(SkinVertex, bone)},
                {5, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(SkinVertex, weight)},
            };
            VkPipelineVertexInputStateCreateInfo inputs{};
            inputs.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            inputs.vertexBindingDescriptionCount = 1;
            inputs.pVertexBindingDescriptions = &binding;
            inputs.vertexAttributeDescriptionCount = shadowVolume ? 1u : (skinned ? 6u : 4u);
            inputs.pVertexAttributeDescriptions = attributes;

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
            raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            raster.depthClampEnable = shadowVolume && m_context.features.depthClamp;
            raster.lineWidth = 1.0f;

            VkPipelineMultisampleStateCreateInfo samples{};
            samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo depthState{};
            depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            depthState.depthTestEnable = depth != Depth::None;
            depthState.depthWriteEnable = depth == Depth::Write;
            depthState.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            if (shadowVolume)
            {
                depthState.stencilTestEnable = VK_TRUE;
                depthState.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_KEEP,
                                    VK_COMPARE_OP_ALWAYS, 0xffu, 0xffu, 0};
                depthState.back = depthState.front;
                depthState.back.passOp = VK_STENCIL_OP_DECREMENT_AND_WRAP;
            }

            VkPipelineColorBlendAttachmentState blendState{};
            blendState.blendEnable = color && blend != Blend::Opaque;
            blendState.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendState.dstColorBlendFactor = blend == Blend::Normal ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
            blendState.colorBlendOp = blend == Blend::Subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
            blendState.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendState.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendState.alphaBlendOp = VK_BLEND_OP_ADD;
            blendState.colorWriteMask = color ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT : 0;
            VkPipelineColorBlendStateCreateInfo blendInfo{};
            blendInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            blendInfo.attachmentCount = 1;
            blendInfo.pAttachments = &blendState;

            const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{};
            dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic.dynamicStateCount = static_cast<uint32_t>(std::size(dynamicStates));
            dynamic.pDynamicStates = dynamicStates;

            VkGraphicsPipelineCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            info.stageCount = static_cast<uint32_t>(stages.size());
            info.pStages = stages.data();
            info.pVertexInputState = &inputs;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &samples;
            info.pDepthStencilState = &depthState;
            info.pColorBlendState = &blendInfo;
            info.pDynamicState = &dynamic;
            info.layout = m_pipelineLayout;
            info.renderPass = m_renderPass;
            return check(vkCreateGraphicsPipelines(m_context.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline), "create geometry pipeline");
        }

        bool VulkanBackend::createTarget(VkExtent2D extent)
        {
            if (m_target && m_target->extent.width == extent.width && m_target->extent.height == extent.height)
                return true;
            const auto &limits = m_context.properties.limits;
            if (extent.width > limits.maxImageDimension2D || extent.height > limits.maxImageDimension2D ||
                extent.width > limits.maxFramebufferWidth || extent.height > limits.maxFramebufferHeight ||
                extent.width > limits.maxViewportDimensions[0] || extent.height > limits.maxViewportDimensions[1])
                return check(VK_ERROR_INITIALIZATION_FAILED, "render target extent exceeds Vulkan limits");
            if (m_sink && m_target && !check(m_context.waitIdle(), "finish presentation before resizing"))
                return false;

            auto target = std::make_unique<Target>(m_context);
            target->extent = extent;
            const VkDeviceSize bytes = static_cast<VkDeviceSize>(extent.width) * extent.height * 4u;
            if (bytes > std::numeric_limits<size_t>::max())
                return check(VK_ERROR_OUT_OF_HOST_MEMORY, "geometry readback extent");
            constexpr auto colorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            constexpr auto depthUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (!check(target->color.create(extent, kColorFormat, 1, colorUsage, VK_IMAGE_ASPECT_COLOR_BIT), "create geometry color image") ||
                !check(target->depth.create(extent, m_depthFormat, 1, depthUsage, depthAspects()), "create geometry depth image") ||
                (!m_sink && !check(target->readback.create(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT), "create geometry readback buffer")) ||
                !createGeometryFramebuffer(target->color.view, target->depth.view, extent, target->framebuffer) ||
                !check(m_effects.createFramebuffer(target->color.view, extent, target->effectFramebuffer), "create main effect framebuffer"))
                return false;

            if (m_hasStencil)
            {
                VkImageViewCreateInfo view{};
                view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                view.image = target->depth.image;
                view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                view.format = m_depthFormat;
                view.subresourceRange = target->depth.range;
                view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                if (!check(vkCreateImageView(m_context.device, &view, nullptr, &target->depthSample), "create geometry depth sample view"))
                    return false;
            }
            m_target = std::move(target);
            return true;
        }

        bool VulkanBackend::createGeometryFramebuffer(VkImageView color, VkImageView depth, VkExtent2D extent,
                                                       VkFramebuffer &framebuffer, VkRenderPass pass)
        {
            const VkImageView attachments[] = {color, depth};
            VkFramebufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            info.renderPass = pass ? pass : m_renderPass;
            info.attachmentCount = static_cast<uint32_t>(std::size(attachments));
            info.pAttachments = attachments;
            info.width = extent.width;
            info.height = extent.height;
            info.layers = 1;
            return check(vkCreateFramebuffer(m_context.device, &info, nullptr, &framebuffer), "create geometry framebuffer");
        }

        bool VulkanBackend::prepareScreenEffects()
        {
            const auto extent = m_target->extent;
            const bool previousReady = m_history.previousView(extent) != VK_NULL_HANDLE;
#if defined(PS2X_HAVE_VULKAN)
            const auto &options = vulkanTuning();
            m_copyPlan.reset(previousReady, options.waterSource, options.hazeSource, options.effectDetail);
#else
            m_copyPlan.reset(previousReady, 0.0f, 0.0f, 0.0f);
#endif
            for (const auto &draw : m_draws)
                m_copyPlan.add(draw.state);
            if (!check(m_history.preparePrevious(extent), "prepare previous-frame image") ||
                !check(m_screenColor.prepare(extent, m_copyPlan), "prepare screen-copy images"))
                return false;
            if (!m_copyPlan.hasReflection())
                return true;

            const auto prepareReflection = [this](uint32_t size) {
                const VkExtent2D extent{size, size};
                if (m_reflection && sameExtent(m_reflection->extent, extent))
                    return true;
                auto mirror = std::make_unique<Target>(m_context);
                mirror->extent = extent;
                constexpr auto colorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                if (!check(mirror->color.create(extent, kColorFormat, 1, colorUsage, VK_IMAGE_ASPECT_COLOR_BIT), "create reflection color image") ||
                    !check(mirror->depth.create(extent, m_depthFormat, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                                depthAspects()), "create reflection depth image") ||
                    !createGeometryFramebuffer(mirror->color.view, mirror->depth.view, extent, mirror->framebuffer))
                    return false;
                m_reflection = std::move(mirror);
                return true;
            };
            const uint32_t size = m_copyPlan.reflectionSize();
            return prepareReflection(size) || (size != 256u && !m_deviceFailed && prepareReflection(256u));
        }

        const char *legacyShadowBlur()
        {
            static const char *rounds = std::getenv("SOTC_SHADOW_BLUR");
            return rounds;
        }

        bool VulkanBackend::prepareShadows()
        {
            m_softShadowOrder = 0;
            m_softShadowStrength = 0.0f;
            static const bool hardShadows = std::getenv("SOTC_SHADOW_HARD") != nullptr;
            if (!m_hasStencil || hardShadows || m_target->softShadowsUnavailable)
                return true;

            for (const auto &draw : m_draws)
            {
                if (!draw.state.shadowVolume || draw.state.reflectionSource || draw.state.background)
                    continue;
                m_softShadowOrder = std::max(m_softShadowOrder, draw.state.order + 1u);
                m_softShadowStrength = draw.state.shadow;
            }
            if (m_softShadowOrder == 0 || m_target->shadowFramebuffer)
                return true;

            auto &target = *m_target;
            const auto extent = target.extent;
            const VkExtent2D reduced{std::max(extent.width / 4u, 1u), std::max(extent.height / 4u, 1u)};
            std::array<std::unique_ptr<FullscreenTarget>, 2> scratch;
            for (uint32_t i = 0; i < scratch.size(); ++i)
            {
                const uint32_t size = i == 0 ? 256u : 128u;
                scratch[i] = std::make_unique<FullscreenTarget>(m_context);
                if (!check(scratch[i]->create(m_effects, kColorFormat,
                                             legacyShadowBlur() ? reduced : VkExtent2D{size, size}),
                           "create reduced shadow image"))
                    return false;
            }

            auto mask = std::make_unique<Image>(m_context);
            if (!check(mask->create(extent, m_shadowMaskFormat, 1, kShadowMaskUsage, VK_IMAGE_ASPECT_COLOR_BIT), "create shadow mask") ||
                !createGeometryFramebuffer(mask->view, target.depth.view, extent, target.shadowFramebuffer, m_shadowMaskPass))
                return false;
#if defined(__ANDROID__)
            if (m_shadowMaskFormat == VK_FORMAT_R8_UNORM)
                std::fprintf(stderr, "[vulkan] Android R8 shadow mask %ux%u (%llu bytes)\n", extent.width, extent.height,
                             static_cast<unsigned long long>(mask->allocationBytes()));
#endif
            target.shadowMask = std::move(mask);
            target.shadowSmall = std::move(scratch);
            return true;
        }

        bool VulkanBackend::prepareEffects()
        {
            const auto extent = m_target->extent;
            constexpr auto colorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            const auto scratch = [this](std::unique_ptr<FullscreenTarget> &target, uint32_t size) {
                if (target)
                    return true;
                auto next = std::make_unique<FullscreenTarget>(m_context);
                if (!check(next->create(m_effects, kColorFormat, {size, size}), "create reduced effect image"))
                    return false;
                target = std::move(next);
                return true;
            };

            if (m_backdropPass)
            {
                if (!m_backdrop || m_backdrop->extent.width != extent.width || m_backdrop->extent.height != extent.height)
                {
                    auto backdrop = std::make_unique<Target>(m_context);
                    backdrop->extent = extent;
                    if (!check(backdrop->color.create(extent, kColorFormat, 1, colorUsage, VK_IMAGE_ASPECT_COLOR_BIT),
                               "create backdrop color image") ||
                        !check(backdrop->depth.create(extent, m_depthFormat, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                                      depthAspects()), "create backdrop depth image") ||
                        !createGeometryFramebuffer(backdrop->color.view, backdrop->depth.view, extent, backdrop->framebuffer))
                        return false;
                    m_backdrop = std::move(backdrop);
                }
                if (fogActive() && !scratch(m_backgroundSmall, 256))
                    return false;
            }

            if (dofActive() && (!scratch(m_dofSmall, 256) ||
                (m_dof.rounds > 0 && !scratch(m_dofHalf, 128)) ||
                (m_dof.rounds > 1 && !scratch(m_dofQuarter, 64))))
                return false;

            if (m_glow.enabled)
            {
                if (!m_target->glow)
                {
                    auto glow = std::make_unique<Image>(m_context);
                    if (!check(glow->create(extent, kColorFormat, 1, colorUsage, VK_IMAGE_ASPECT_COLOR_BIT),
                               "create glow layer image") ||
                        !createGeometryFramebuffer(glow->view, m_target->depth.view, extent, m_target->glowFramebuffer))
                        return false;
                    m_target->glow = std::move(glow);
                }
                if (m_glow.amountB > 0.0f)
                {
                    const uint32_t sizes[] = {256, 128, 64, 64};
                    for (size_t i = 0; i < std::size(sizes) && i <= static_cast<size_t>(std::max(m_glow.rounds, 0)); ++i)
                        if (!scratch(m_glowSmall[i], sizes[i]))
                            return false;
                }
            }

            if (!prepareShadows())
            {
                if (m_deviceFailed)
                    return false;
                // The scene's stencil can still produce hard shadows if the mask cannot be allocated.
                m_target->softShadowsUnavailable = true;
                m_softShadowOrder = 0;
            }

            if (!m_blurs.empty() && !check(ensureColorImage(m_context, extent, m_target->blurSnapshot), "prepare screen blur snapshot"))
                return false;

            if (m_bloom.enabled)
            {
                static const bool legacy = std::getenv("SOTC_BLOOM_OLD") != nullptr;
                m_bloomQuality.gs = !legacy;
#if defined(PS2X_HAVE_VULKAN)
                if (legacy)
                {
                    const auto &options = vulkanTuning();
                    m_bloomQuality.rounds = std::clamp(static_cast<int>(options.bloomRounds + 0.5f), 1, 8);
                    m_bloomQuality.spread = options.bloomSpread;
                }
#endif
                const bool writesHistory = legacy || m_bloom.temporal > 0.0f;
                const auto historyExtent = BloomPass::historyExtent(extent, m_bloomQuality);
                if (!check(m_bloomPass.prepare(extent, m_bloomQuality), "allocate bloom passes") ||
                    !check(m_history.prepareBloom(extent, historyExtent, m_bloomQuality.gs, writesHistory), "prepare bloom history"))
                    return false;
            }

            const VkDescriptorImageInfo images[] = {
                {m_samplers[3], m_white->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {m_samplers[3], fogActive() ? m_backgroundSmall->image.view : m_white->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            };
            VkWriteDescriptorSet writes[2]{};
            for (uint32_t i = 0; i < std::size(writes); ++i)
            {
                auto &write = writes[i];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = m_uniformSets[i];
                write.dstBinding = 1;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &images[i];
            }
            vkUpdateDescriptorSets(m_context.device, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);

            return (!fogActive() && !dofActive() && !m_glow.enabled && !m_bloom.enabled &&
                    m_softShadowOrder == 0 && m_blurs.empty()) ||
                check(m_effects.beginFrame(), "reset fullscreen descriptors");
        }

        bool VulkanBackend::ensureUniformStorage(size_t slots)
        {
            if (slots > std::numeric_limits<uint32_t>::max() / m_uniformStride)
                return check(VK_ERROR_OUT_OF_HOST_MEMORY, "geometry uniform offsets exceed uint32_t");
            const VkDeviceSize bytes = slots * m_uniformStride;
            if (m_uniforms && m_uniforms->size >= bytes)
                return true;

            auto storage = std::make_unique<HostBuffer>(m_context);
            const VkDeviceSize previous = m_uniforms ? m_uniforms->size : 32u * 1024u;
            if (!check(storage->create(std::max(bytes, previous * 2u), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT), "create geometry uniform buffer"))
                return false;
            const VkDescriptorBufferInfo info{storage->buffer, 0, sizeof(GeometryUniforms)};
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            write.pBufferInfo = &info;
            for (const auto set : m_uniformSets)
            {
                write.dstSet = set;
                vkUpdateDescriptorSets(m_context.device, 1, &write, 0, nullptr);
            }
            m_uniforms = std::move(storage);
            return true;
        }

        bool VulkanBackend::uploadSkinPalettes()
        {
            if (m_skinColumns.empty())
                return true;
            const VkDeviceSize bytes = m_skinColumns.size() * sizeof(float);
            if (!m_skinPaletteBuffer || m_skinPaletteBuffer->size < bytes)
            {
                auto storage = std::make_unique<HostBuffer>(m_context);
                const VkDeviceSize previous = m_skinPaletteBuffer ? m_skinPaletteBuffer->size : 16u * 1024u;
                const VkDeviceSize limit = m_context.properties.limits.maxStorageBufferRange;
                const VkDeviceSize capacity = std::min(limit, std::max(bytes, previous * 2u));
                if (!check(storage->create(capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), "create skin palette buffer"))
                    return false;

                const VkDescriptorBufferInfo info{storage->buffer, 0, capacity};
                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstBinding = 2;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                write.pBufferInfo = &info;
                for (const auto set : m_uniformSets)
                {
                    write.dstSet = set;
                    vkUpdateDescriptorSets(m_context.device, 1, &write, 0, nullptr);
                }
                m_skinPaletteBuffer = std::move(storage);
            }
            // Palette rewrites happen after draw() but before endFrame(). The
            // previous submission is retired before writing this mapped buffer.
            std::memcpy(m_skinPaletteBuffer->data, m_skinColumns.data(), static_cast<size_t>(bytes));
            m_skinPaletteBuffer->dirty = true;
            return check(m_skinPaletteBuffer->flush(), "flush geometry skin palettes");
        }

        VkResult VulkanBackend::createTexturePool(uint32_t capacity, VkDescriptorPool &pool)
        {
            const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity};
            VkDescriptorPoolCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            info.maxSets = capacity;
            info.poolSizeCount = 1;
            info.pPoolSizes = &poolSize;
            return vkCreateDescriptorPool(m_context.device, &info, nullptr, &pool);
        }

        bool VulkanBackend::ensureTexturePool(size_t sets)
        {
            if (m_texturePool && m_textureSetCapacity >= sets)
                return check(vkResetDescriptorPool(m_context.device, m_texturePool, 0), "reset geometry texture descriptors");
            const uint32_t capacity = static_cast<uint32_t>(std::max<size_t>(sets, 64));
            VkDescriptorPool next = VK_NULL_HANDLE;
            if (!check(createTexturePool(capacity, next), "create geometry texture descriptors"))
                return false;
            if (m_texturePool)
                vkDestroyDescriptorPool(m_context.device, m_texturePool, nullptr);
            m_texturePool = next;
            m_textureSetCapacity = capacity;
            return true;
        }

        bool VulkanBackend::initializePersistentTextureSets()
        {
            auto cache = std::make_unique<PersistentTextureSets>(m_context);
            constexpr auto capacity = PersistentTextureSets::capacity;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            auto result = createTexturePool(capacity, pool);
            if (result == VK_SUCCESS)
            {
                cache->pool = pool;
                std::array<VkDescriptorSetLayout, capacity> layouts;
                layouts.fill(m_setLayouts[0]);
                VkDescriptorSetAllocateInfo allocation{};
                allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                allocation.descriptorPool = cache->pool;
                allocation.descriptorSetCount = capacity;
                allocation.pSetLayouts = layouts.data();
                result = vkAllocateDescriptorSets(m_context.device, &allocation, cache->available.data());
            }
            if (result == VK_ERROR_DEVICE_LOST)
                return check(result, "create persistent texture descriptors");
            if (result != VK_SUCCESS)
            {
                std::fprintf(stderr, "[vulkan] persistent texture descriptors unavailable (VkResult %d)\n", int(result));
                return true;
            }
            m_persistentTextureSets = std::move(cache);
            std::fputs("[vulkan] persistent texture descriptors enabled\n", stderr);
            return true;
        }

        bool VulkanBackend::makeMesh(Mesh &mesh, HostArena &arena, const void *vertices, uint32_t count,
                                    const uint32_t *indices, uint32_t indexCount, size_t stride)
        {
            if (!vertices || count < 3 || (!indexCount && count % 3 != 0) || (indexCount && (!indices || indexCount % 3 != 0)))
                return false;
            const auto bytes = static_cast<VkDeviceSize>(count) * stride;
            if (bytes > std::numeric_limits<size_t>::max())
                return false;
            if (indexCount && std::any_of(indices, indices + indexCount, [&](uint32_t i) { return i >= count; }))
                return false;

            if (!check(arena.allocate(bytes, mesh.vertices, m_bindVertexPages ? stride : 0), "allocate geometry vertex slice"))
                return false;
            std::memcpy(mesh.vertices.storage->data + mesh.vertices.offset, vertices, static_cast<size_t>(bytes));
            mesh.vertices.storage->dirty = true;
            if (indexCount)
            {
                const auto indexBytes = static_cast<VkDeviceSize>(indexCount) * sizeof(uint32_t);
                if (indexBytes > std::numeric_limits<size_t>::max() ||
                    !check(arena.allocate(indexBytes, mesh.indices), "allocate geometry index slice"))
                    return false;
                std::memcpy(mesh.indices.storage->data + mesh.indices.offset, indices, static_cast<size_t>(indexBytes));
                mesh.indices.storage->dirty = true;
            }
            mesh.count = indexCount ? indexCount : count;
            mesh.vertexCount = count;
            mesh.used = m_frame;
            return true;
        }

        void VulkanBackend::uploadMesh(uint64_t id, const Vertex *vertices, uint32_t count, bool perFrame)
        {
            if (m_deviceFailed)
                return;
            auto &meshes = perFrame ? m_frameMeshes : m_meshes;
            if (!perFrame && m_geometryInFlight)
                if (const auto old = meshes.find(id); old != meshes.end())
                    m_replacedMeshes.push_back(old->second);
            Mesh mesh;
            if (makeMesh(mesh, perFrame ? m_frameArena : m_staticArena, vertices, count, nullptr, 0))
                meshes.insert_or_assign(id, std::move(mesh));
            else
                meshes.erase(id);
        }

        void VulkanBackend::uploadSkinnedMesh(uint64_t id, const SkinVertex *vertices, uint32_t count,
                                              const uint32_t *indices, uint32_t indexCount)
        {
            if (m_deviceFailed || !canSkin() || !vertices || count < 3 || !indices || !indexCount || indexCount % 3 != 0)
                return;

            Mesh mesh;
            mesh.skinned = true;
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto &vertex = vertices[i];
                for (size_t influence = 0; influence < std::size(vertex.bone); ++influence)
                {
                    const float weight = vertex.weight[influence];
                    if (weight == 0.0f)
                        continue;
                    const float bone = vertex.bone[influence];
                    if (!std::isfinite(weight) || !(bone >= 0.0f && bone <= kSkinPaletteQwords - 4))
                        return;
                    mesh.skinQwords = std::max(mesh.skinQwords, static_cast<uint32_t>(bone + 0.5f) + 4);
                }
            }
            if (m_geometryInFlight)
                if (const auto old = m_meshes.find(id); old != m_meshes.end())
                    m_replacedMeshes.push_back(old->second);
            if (makeMesh(mesh, m_staticArena, vertices, count, indices, indexCount, sizeof(SkinVertex)))
                m_meshes.insert_or_assign(id, std::move(mesh));
            else
                m_meshes.erase(id);
        }

        uint32_t VulkanBackend::framePalette(const float *qwords, uint32_t count)
        {
            if (m_deviceFailed || !canSkin() || !qwords || !count || count > kSkinPaletteQwords)
                return 0;
            const size_t offset = m_skinColumns.size() / 4u;
            if (offset + count > m_context.properties.limits.maxStorageBufferRange / (sizeof(float) * 4u))
                return 0;
            m_skinColumns.insert(m_skinColumns.end(), qwords, qwords + count * 4u);
            m_skinPalettes.push_back({static_cast<uint32_t>(offset), count});
            return static_cast<uint32_t>(m_skinPalettes.size());
        }

        void VulkanBackend::rewriteFramePalette(uint32_t handle, const float *qwords, uint32_t count)
        {
            if (!handle || handle > m_skinPalettes.size() || !qwords || !count)
                return;
            const auto &palette = m_skinPalettes[handle - 1u];
            if (count <= palette.count)
                std::copy_n(qwords, count * 4u, m_skinColumns.data() + size_t(palette.offset) * 4u);
        }

        Vertex *VulkanBackend::frameMesh(uint32_t count)
        {
            cancelFrameMesh();
            if (m_deviceFailed)
                return nullptr;
            m_vertexScratch.resize(count);
            m_pendingVertices = count;
            return m_vertexScratch.data();
        }

        uint32_t *VulkanBackend::frameMeshIndices(uint32_t count, uint32_t &base)
        {
            base = 0;
            if (!m_pendingVertices)
                return nullptr;
            m_indexScratch.resize(count);
            m_pendingIndices = count;
            return m_indexScratch.data();
        }

        void VulkanBackend::commitFrameMesh(uint64_t id, uint32_t count, uint32_t indexCount)
        {
            if (m_deviceFailed)
                return;
            if (count <= m_pendingVertices && indexCount <= m_pendingIndices)
                uploadFrameMesh(id, m_vertexScratch.data(), count, m_indexScratch.data(), indexCount);
            else
                m_frameMeshes.erase(id);
            cancelFrameMesh();
        }

        void VulkanBackend::uploadFrameMesh(uint64_t id, const Vertex *vertices, uint32_t count,
                                            const uint32_t *indices, uint32_t indexCount)
        {
            if (m_deviceFailed)
                return;
            Mesh mesh;
            if (makeMesh(mesh, m_frameArena, vertices, count, indices, indexCount))
                m_frameMeshes.insert_or_assign(id, std::move(mesh));
            else
                m_frameMeshes.erase(id);
        }

        bool VulkanBackend::queueTexture(std::shared_ptr<Texture> texture, VkExtent2D extent, const uint8_t *pixels, uint32_t levels)
        {
            uint32_t maxLevels = 1;
            for (uint32_t dimension = std::max(extent.width, extent.height); dimension > 1; dimension /= 2)
                ++maxLevels;
            const uint32_t limit = m_context.properties.limits.maxImageDimension2D;
            if (!extent.width || !extent.height || extent.width > limit || extent.height > limit || levels > maxLevels || !pixels)
                return false;

            TextureUpload upload;
            upload.texture = std::move(texture);
            upload.regions.reserve(levels);
            VkDeviceSize bytes = 0;
            for (uint32_t level = 0, w = extent.width, h = extent.height; level < levels; ++level)
            {
                VkBufferImageCopy region{};
                region.bufferOffset = bytes;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                region.imageExtent = {w, h, 1};
                upload.regions.push_back(region);
                bytes += static_cast<VkDeviceSize>(w) * h * 4u;
                w = std::max(w / 2u, 1u);
                h = std::max(h / 2u, 1u);
            }
            if (bytes > std::numeric_limits<size_t>::max())
                return false;

            auto *timing = m_alphaProfile ? &m_alphaProfile->textureUploads : nullptr;
            if (timing)
            {
                if (timing->count++ == 0)
                {
                    timing->firstUs = ps2_stats::nowUs();
                    timing->vblank = ps2_stats::vblanks.load(std::memory_order_relaxed);
                    timing->vif1 = ps2_stats::vif1Chains.load(std::memory_order_relaxed);
                }
                timing->bytes += bytes;
            }
            const uint64_t imageStart = timing ? ps2_stats::nowUs() : 0;
            const auto imageResult = upload.texture->create(extent, kColorFormat, levels,
                                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                                          VK_IMAGE_ASPECT_COLOR_BIT);
            if (timing)
                timing->imageUs += ps2_stats::nowUs() - imageStart;
            if (!check(imageResult, "create geometry texture"))
                return false;

            const uint64_t stagingStart = timing ? ps2_stats::nowUs() : 0;
            const auto stagingResult = m_uploadArena.allocate(bytes, upload.source);
            if (timing)
                timing->stagingUs += ps2_stats::nowUs() - stagingStart;
            if (!check(stagingResult, "allocate geometry texture staging slice"))
                return false;
            for (auto &region : upload.regions)
                region.bufferOffset += upload.source.offset;

            const uint64_t copyStart = timing ? ps2_stats::nowUs() : 0;
            std::memcpy(upload.source.storage->data + upload.source.offset, pixels, static_cast<size_t>(bytes));
            upload.source.storage->dirty = true;
            const size_t baseBytes = static_cast<size_t>(extent.width) * extent.height * 4u;
            const uint64_t alphaStart = timing ? ps2_stats::nowUs() : 0;
            upload.texture->alpha = textureAlphaRanges(pixels, baseBytes, static_cast<size_t>(bytes));
            if (timing)
            {
                timing->copyUs += alphaStart - copyStart;
                timing->alphaUs += ps2_stats::nowUs() - alphaStart;
            }
            upload.texture->used = m_frame;
            m_uploads.push_back(std::move(upload));
            return true;
        }

        void VulkanBackend::uploadTexture(uint64_t id, uint32_t width, uint32_t height, const uint8_t *pixels, uint32_t levels)
        {
            if (!id || m_deviceFailed)
                return;
            const auto old = m_textures.find(id);
            if (m_geometryInFlight && old != m_textures.end())
                m_replacedTextures.push_back(old->second);
#if defined(__ANDROID__)
            const auto previousBytes = old != m_textures.end() ? old->second->allocationBytes() : 0;
#endif
            auto texture = std::make_shared<Texture>(m_context);
            if (queueTexture(texture, {width, height}, pixels, std::max(1u, levels)))
            {
                [[maybe_unused]] const auto cached = m_textures.insert_or_assign(id, std::move(texture)).first;
#if defined(__ANDROID__)
                // The allocation accounts for every mip, including driver padding.
                m_androidTextureCache.replace(previousBytes, cached->second->allocationBytes());
#endif
            }
            else if (old != m_textures.end())
            {
#if defined(__ANDROID__)
                m_androidTextureCache.replace(previousBytes, 0);
#endif
                m_textures.erase(old);
            }
        }

        void VulkanBackend::recordUploads()
        {
            const auto transferBarrier = [](const Texture &texture) {
                VkImageMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = texture.image;
                barrier.subresourceRange = texture.range;
                return barrier;
            };
            const auto copy = [this](const TextureUpload &upload) {
                vkCmdCopyBufferToImage(m_cmd, upload.source.storage->buffer, upload.texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<uint32_t>(upload.regions.size()), upload.regions.data());
            };
            const auto prepareShaderRead = [](VkImageMemoryBarrier &barrier) {
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            };

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            if (m_batchUploadBarriers && m_uploads.size() > 1)
            {
                // Each upload owns a distinct image, including replacements of the same texture ID.
                m_uploadBarriers.clear();
                m_uploadBarriers.reserve(m_uploads.size());
                for (const auto &upload : m_uploads)
                    m_uploadBarriers.push_back(transferBarrier(*upload.texture));
                const auto barrierCount = static_cast<uint32_t>(m_uploadBarriers.size());
                vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     0, nullptr, 0, nullptr, barrierCount, m_uploadBarriers.data());
                for (const auto &upload : m_uploads)
                    copy(upload);
                for (auto &barrier : m_uploadBarriers)
                    prepareShaderRead(barrier);
                vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                                     0, nullptr, 0, nullptr, barrierCount, m_uploadBarriers.data());
                return;
            }
#endif

            for (const auto &upload : m_uploads)
            {
                auto barrier = transferBarrier(*upload.texture);
                vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     0, nullptr, 0, nullptr, 1, &barrier);
                copy(upload);
                prepareShaderRead(barrier);
                vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                                     0, nullptr, 0, nullptr, 1, &barrier);
            }
        }

        void VulkanBackend::draw(uint64_t id, const float clip[16], const DrawState &state, float nearClip)
        {
            if (!clip || m_deviceFailed)
                return;
            m_draws.emplace_back(id, clip, state, nearClip);
        }

#if defined(SOTC_DESKTOP_VULKAN_WORKER)
        void VulkanBackend::endFrameWithDraws(std::vector<Draw> &draws, uint32_t width, uint32_t height)
        {
            // Draws are CPU input only. Even if recording throws, give the
            // allocation back to its frame and drop pointers into that storage.
            struct ReturnDraws
            {
                VulkanBackend &backend;
                std::vector<Draw> &draws;
                ~ReturnDraws()
                {
                    backend.m_drawOrder.clear();
                    backend.m_draws.swap(draws);
                }
            } restore{*this, draws};
            m_draws.swap(draws);
            endFrame(width, height);
        }
#endif

        bool VulkanBackend::skipEffectDraw(const DrawState &state)
        {
            if (state.shadowVolume && !m_hasStencil)
                diagnose(Diagnostic::Shadows, "shadow volume draws skipped: no sampled depth/stencil format");
            else if ((state.skinPalette || state.skinPaletteCount) && !canSkin())
                diagnose(Diagnostic::Skinning, "GPU-skinned draws skipped (CPU posing is available)");
            else
                return false;
            return true;
        }

        bool VulkanBackend::textureSet(Texture &texture, uint32_t clamp, VkDescriptorSet &set)
        {
            const auto bit = static_cast<uint8_t>(1u << clamp);
            auto &cached = texture.sets[clamp];
            if (texture.persistentMask & bit)
            {
                if (m_alphaProfile)
                    ++m_alphaProfile->textureSetHits;
                set = cached;
                return true;
            }
            if (texture.descriptorFrame != m_frame)
            {
                texture.descriptorFrame = m_frame;
                if (!texture.persistentMask)
                    texture.sets.fill(VK_NULL_HANDLE);
                else
                    for (uint32_t i = 0; i < texture.sets.size(); ++i)
                        if (!(texture.persistentMask & (1u << i)))
                            texture.sets[i] = VK_NULL_HANDLE;
            }
            if (!cached)
            {
                auto *cache = m_persistentTextureSets.get();
                if (cache && cache->freeCount)
                {
                    const bool recycled = cache->freeCount > cache->freshCount;
                    cached = cache->available[--cache->freeCount];
                    if (!recycled)
                        --cache->freshCount;
                    updateTextureSet(texture.view, clamp, cached);
                    texture.persistentSets = cache;
                    texture.persistentMask |= bit;
                    if (m_alphaProfile)
                    {
                        ++m_alphaProfile->textureSetWrites;
                        m_alphaProfile->textureSetRecycled += recycled;
                    }
                }
                else if (!writeTextureSet(texture.view, clamp, cached))
                    return false;
            }
            set = cached;
            return true;
        }

        bool VulkanBackend::writeTextureSet(VkImageView view, uint32_t clamp, VkDescriptorSet &set)
        {
            if (m_persistentTextureSets && (!m_texturePool || m_transientTextureFrame != m_frame))
            {
                // Effects and cache overflow still use a per-frame pool, initialized
                // only if we actually encounter a transient descriptor this frame.
                if (!ensureTexturePool(m_draws.size()))
                    return false;
                m_transientTextureFrame = m_frame;
            }
            VkDescriptorSetAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            allocation.descriptorPool = m_texturePool;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &m_setLayouts[0];
            if (!check(vkAllocateDescriptorSets(m_context.device, &allocation, &set), "allocate geometry texture descriptor"))
                return false;
            updateTextureSet(view, clamp, set);
            if (m_alphaProfile)
                ++m_alphaProfile->transientTextureSetWrites;
            return true;
        }

        void VulkanBackend::updateTextureSet(VkImageView view, uint32_t clamp, VkDescriptorSet set)
        {
            const VkDescriptorImageInfo info{m_samplers[clamp], view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = set;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &info;
            vkUpdateDescriptorSets(m_context.device, 1, &write, 0, nullptr);
        }

        void VulkanBackend::writeUniform(const Draw &draw, uint32_t offset, uint32_t textureMode, uint32_t alphaMode, uint32_t paletteOffset)
        {
            const auto &state = draw.state;
            auto *destination = m_uniforms->data + offset;
            std::memcpy(destination + offsetof(GeometryUniforms, clip), draw.clip, sizeof(draw.clip));
            // Only lit and Fresnel vertices read the light matrices. Shadow vertices use clip alone.
            if (state.lit || state.fresnel)
                std::memcpy(destination + offsetof(GeometryUniforms, directions), state.light, sizeof(state.light));

            // Stage only the remaining fields, including reserved bytes, for a contiguous mapped write.
            constexpr size_t tail = offsetof(GeometryUniforms, material);
            GeometryUniforms uniforms;
            auto *fields = reinterpret_cast<uint8_t *>(&uniforms) + tail;
            std::memset(fields, 0, sizeof(uniforms) - tail);
            uniforms.material[0] = state.opacity;
            uniforms.material[1] = state.uvOffset[0];
            uniforms.material[2] = state.uvOffset[1];
            std::copy_n(m_fog.colour, 3, uniforms.fog);
            uniforms.fog[3] = m_fog.base;
            uniforms.texture[0] = state.lodK;
            uniforms.texture[1] = state.lodScale;
            uniforms.texture[2] = std::max(0.0f, state.maxLod);
            uniforms.texture[3] = m_fog.scale;
            if (textureMode == kTextureReflection || textureMode == kTextureRefraction)
            {
                std::copy_n(state.reflectionTint, 4, uniforms.debug);
                if (textureMode == kTextureReflection)
                    std::copy_n(state.mirrorRipple, 2, uniforms.texture);
            }
            else if (state.debugColour)
            {
                for (uint32_t channel = 0; channel < 3; ++channel)
                    uniforms.debug[channel] = static_cast<float>((state.debugColour >> (channel * 8)) & 0xffu) / 255.0f;
                uniforms.debug[3] = 1.0f;
            }
            uniforms.state[0] = textureMode;
            uniforms.state[1] = state.fresnel ? kLightFresnel : (state.lit ? kLightDiffuse : kLightNone);
            const bool suppressMaterialFog = !state.background && state.order == 18u && state.backgroundVertexFog;
            // 2: the fog worked out for each pixel (Smooth fog).
            uniforms.state[2] = m_fog.vertexFog && !state.screen && !suppressMaterialFog &&
                (!state.background || state.backgroundVertexFog) ? (smoothFog() ? 2u : 1u) : 0u;
            uniforms.state[3] = alphaMode;
            uniforms.alphaReference = state.alphaReference;
            uniforms.paletteOffset = paletteOffset;
            uniforms.screenSize[0] = static_cast<float>(m_target->extent.width);
            uniforms.screenSize[1] = static_cast<float>(m_target->extent.height);
            uniforms.screenSize[2] = draw.nearClip;
            if (fogActive() && state.fogged && !state.background && !state.reflectionSource)
            {
                uniforms.depthFog[0] = m_fog.start;
                uniforms.depthFog[1] = m_fog.width;
                uniforms.depthFog[2] = static_cast<float>(m_fog.steps);
                uniforms.depthFog[3] = 1.0f;
            }
            std::memcpy(destination + tail, fields, sizeof(uniforms) - tail);
            m_uniforms->dirty = true;
        }

        bool VulkanBackend::prepareDraws()
        {
            if (m_draws.empty())
                return true;
            auto *prep = m_alphaProfile && m_alphaProfile->sampleDrawPrep && m_frame % 4u == 0 ? &m_alphaProfile->drawPrep : nullptr;
            const uint64_t setupStart = prep ? ps2_stats::nowUs() : 0;
            if (!ensureUniformStorage(m_draws.size()) ||
                (!m_persistentTextureSets && !ensureTexturePool(m_draws.size())) || !uploadSkinPalettes())
                return false;
            const uint64_t sortStart = m_alphaProfile ? ps2_stats::nowUs() : 0;
            if (prep)
            {
                prep->samples = 1;
                prep->setupUs = sortStart - setupStart;
                prep->draws = m_draws.size();
            }
            if (m_bucketDrawOrder)
            {
                constexpr uint32_t layerCount = 64;
                std::array<size_t, layerCount + 1> next{};
                for (const auto &draw : m_draws)
                    ++next[std::min(draw.state.order, layerCount)];

                // Prefix sums give each layer its own range. Fill each range in submission order.
                size_t first = 0;
                for (auto &bucket : next)
                {
                    const size_t count = bucket;
                    bucket = first;
                    first += count;
                }
                m_drawOrder.resize(m_draws.size());
                const size_t overflow = next.back();
                for (const auto &draw : m_draws)
                    m_drawOrder[next[std::min(draw.state.order, layerCount)]++] = &draw;
                if (m_drawOrder.size() - overflow > 1)
                {
                    std::stable_sort(m_drawOrder.begin() + overflow, m_drawOrder.end(), [](const Draw *left, const Draw *right) {
                        return left->state.order < right->state.order;
                    });
                }
            }
            else
            {
                std::stable_sort(m_draws.begin(), m_draws.end(), [](const Draw &left, const Draw &right) {
                    return left.state.order < right.state.order;
                });
            }
            if (m_alphaProfile)
                m_alphaProfile->sortUs = ps2_stats::nowUs() - sortStart;
            m_prepared.reserve(m_draws.size());
            const VkImageView previous = m_history.previousView(m_target->extent);
            std::array<VkDescriptorSet, kTexturePrevious + 1> effectSets{};
            const bool hasFrameMeshes = !m_frameMeshes.empty();
            uint64_t lastTextureId = 0;
            Texture *lastTexture = nullptr;
            uint32_t offset = 0;
            for (size_t i = 0; i < m_draws.size(); ++i)
            {
                const auto &draw = m_bucketDrawOrder ? *m_drawOrder[i] : m_draws[i];
                const auto &state = draw.state;
                if (skipEffectDraw(state))
                    continue;
                uint32_t textureMode = state.texture ? kTextureModel : kTextureNone;
                VkImageView effectView = VK_NULL_HANDLE;
                const bool beforeCapture = state.reflectionSource || (fogActive() && state.background);
                if (state.previousFrame)
                {
                    textureMode = kTexturePrevious;
                    effectView = previous;
                }
                else if (state.reflectionSample)
                {
                    textureMode = kTextureReflection;
                    if (m_copyPlan.hasReflection() && !state.reflectionSource)
                        effectView = m_reflection->color.view;
                }
                else if (state.refractionSample)
                {
                    textureMode = kTextureRefraction;
                    if (m_copyPlan.waterSource() == ScreenSource::Previous)
                        effectView = previous;
                    else if (!beforeCapture && state.order >= WaterCaptureOrder)
                        effectView = m_screenColor.waterView();
                }
                else if (state.screenCopy)
                {
                    textureMode = kTextureScreenCopy;
                    if (m_copyPlan.hazeSource() == ScreenSource::Previous)
                        effectView = previous;
                    else if (!beforeCapture)
                        effectView = m_screenColor.hazeView();
                }
                const bool sceneTexture = textureMode >= kTextureReflection;
                if (sceneTexture && !effectView)
                    continue;
                const auto frameMesh = hasFrameMeshes ? m_frameMeshes.find(draw.mesh) : m_frameMeshes.end();
                Mesh *mesh;
                if (frameMesh != m_frameMeshes.end())
                    mesh = &frameMesh->second;
                else
                {
                    const auto keptMesh = m_meshes.find(draw.mesh);
                    if (keptMesh == m_meshes.end())
                    {
                        diagnose(Diagnostic::MissingMesh, "draw references a missing mesh; skipped");
                        continue;
                    }
                    mesh = &keptMesh->second;
                }
                uint32_t paletteOffset = 0;
                if (mesh->skinned || state.skinPalette || state.skinPaletteCount)
                {
                    const SkinPalette *palette = state.skinPalette && state.skinPalette <= m_skinPalettes.size() ?
                        &m_skinPalettes[state.skinPalette - 1u] : nullptr;
                    if (!mesh->skinned || state.shadowVolume || !palette || !state.skinPaletteCount ||
                        state.skinPaletteCount > palette->count || state.skinPaletteCount < mesh->skinQwords)
                    {
                        diagnose(Diagnostic::Skinning, "draw references an incompatible mesh or skin palette; skipped");
                        continue;
                    }
                    paletteOffset = palette->offset;
                }

                VkDescriptorSet set = VK_NULL_HANDLE;
                AlphaRange texels = UntexturedAlpha;
                if (sceneTexture)
                {
                    auto &cached = effectSets[textureMode];
                    if (!cached && !writeTextureSet(effectView, 3u, cached))
                        return false;
                    set = cached;
                }
                else
                {
                    Texture *texture = m_white.get();
                    if (state.texture)
                    {
                        // Texture uploads and eviction happen outside this loop.
                        if (state.texture != lastTextureId)
                        {
                            const auto found = m_textures.find(state.texture);
                            lastTextureId = state.texture;
                            lastTexture = found != m_textures.end() ? found->second.get() : nullptr;
                        }
                        if (!lastTexture)
                        {
                            diagnose(Diagnostic::MissingTexture, "draw references a missing texture; using vertex colors");
                            textureMode = kTextureNone;
                        }
                        else
                        {
                            texture = lastTexture;
                            texels = texture->alpha.forMaxLod(std::max(0.0f, state.maxLod));
                        }
                    }
                    texture->used = m_frame;
                    if (!textureSet(*texture, textureMode == kTextureModel ? state.clamp & 3u : 0u, set))
                        return false;
                }
                mesh->used = m_frame;
                if ((mesh->vertices.storage->dirty && !check(mesh->vertices.storage->flush(), "flush geometry vertices")) ||
                    (mesh->indices.storage && mesh->indices.storage->dirty &&
                     !check(mesh->indices.storage->flush(), "flush geometry indices")))
                    return false;

                const auto blend = static_cast<size_t>(state.blend) < m_pipelines.size() ? state.blend : Blend::Normal;
                // The backdrop pass has its own freshly-cleared depth attachment.
                // The main scene starts with fresh Z after the backdrop is copied.
                const bool depthBackdrop = m_backdropPass && state.background && !state.reflectionSource;
                const bool depthFree = state.screen || (state.background && !depthBackdrop);
                const bool testDepth = !depthFree || state.screenDepthTest;
                const bool writeDepth = testDepth && !state.screenDepthTest && !state.overlay && !state.noDepthWrite &&
                    (blend != Blend::Additive || state.writeDepth);
                // FB_ONLY always keeps color and writes depth only where alpha passes.
                const bool framebufferOnlyAlpha = state.framebufferOnlyAlphaFail &&
                    !state.fresnel && !sceneTexture && !state.debugColour;
                auto alphaTest = FramebufferAlphaTest::AllPass;
                if (framebufferOnlyAlpha && writeDepth && state.alphaReference != 0)
                {
                    if (!mesh->alpha)
                    {
                        const auto *vertices = mesh->vertices.storage->data + mesh->vertices.offset;
                        const size_t stride = mesh->skinned ? sizeof(SkinVertex) : sizeof(Vertex);
                        mesh->alpha = meshAlphaRange(vertices, mesh->vertexCount, stride);
                    }
                    alphaTest = classifyFramebufferAlpha(*mesh->alpha, texels, state.opacity, state.alphaReference);
                }
                AlphaDepth alphaDepth = AlphaDepth::None;
                if (alphaTest == FramebufferAlphaTest::Mixed)
                {
                    const bool overwritesColor = blend == Blend::Opaque || (blend == Blend::Normal && state.alphaReference >= 128);
                    alphaDepth = overwritesColor && mesh->count > 3 ? AlphaDepth::Prepass : AlphaDepth::PerPrimitive;
                    if (m_alphaProfile && m_alphaProfile->probePrimitives && alphaDepth == AlphaDepth::PerPrimitive)
                        m_alphaProfile->probes.push_back({mesh, texels, state.opacity, state.alphaReference});
                }
                const Depth depth = writeDepth && alphaTest == FramebufferAlphaTest::AllPass
                    ? Depth::Write : (testDepth ? Depth::Test : Depth::None);

                const auto &pipelines = mesh->skinned ? m_skinnedPipelines : m_pipelines;
                const auto pipeline = state.shadowVolume ? m_shadowPipeline :
                    pipelines[static_cast<size_t>(blend)][static_cast<size_t>(depth)];
                PreparedDraw prepared{mesh, state.order, state.background, state.reflectionSource, pipeline, set, offset, alphaDepth};
                prepared.shadowVolume = state.shadowVolume;
                prepared.shadowStrength = state.shadow;
                if (m_groupAlphaPhases && alphaDepth == AlphaDepth::PerPrimitive && !mesh->skinned &&
                    !state.reflectionSource && !state.shadowVolume && mesh->count > 3)
                {
                    // Main geometry and glow use the same extent. Compute the
                    // grouping once even when the draw is replayed for glow.
                    prepared.alphaGroupFirst = m_alphaGroups.size();
                    const auto *vertices = mesh->vertices.storage->data + mesh->vertices.offset;
                    const auto *indices = mesh->indices.storage ? mesh->indices.storage->data + mesh->indices.offset : nullptr;
                    const auto extent = m_target->extent;
                    const uint64_t groupStart = prep ? ps2_stats::nowUs() : 0;
                    prepared.alphaDrawsSaved = m_alphaStrips && !indices
                        ? appendStripAlphaGroups(vertices, mesh->count / 3u, draw.clip, extent.width, extent.height, m_alphaGroups)
                        : appendDisjointAlphaGroups(vertices, indices, mesh->count / 3u, draw.clip,
                                                    extent.width, extent.height, m_alphaGroups);
                    if (prep)
                    {
                        prep->groupUs += ps2_stats::nowUs() - groupStart;
                        ++prep->groupCalls;
                        prep->cachedGroupCalls += mesh->vertices.storage->hostCached &&
                            (!mesh->indices.storage || mesh->indices.storage->hostCached);
                        prep->triangles += mesh->count / 3u;
                    }
                    prepared.alphaGroupCount = m_alphaGroups.size() - prepared.alphaGroupFirst;
                }
                const uint64_t uniformStart = prep ? ps2_stats::nowUs() : 0;
                // Keep the tail of untextured GS screen fades through zero alpha.
                const bool screenFade = state.screen && !testDepth && !state.texture &&
                    textureMode == kTextureNone && blend == Blend::Normal;
                const uint32_t alphaMode = framebufferOnlyAlpha || screenFade ? kAlphaKeepColour : kAlphaCutout;
                writeUniform(draw, offset, textureMode, alphaMode, paletteOffset);
                if (prep)
                    prep->uniformUs += ps2_stats::nowUs() - uniformStart;
                offset += static_cast<uint32_t>(m_uniformStride);
                m_prepared.push_back(prepared);
            }
            return check(m_uniforms->flush(), "flush geometry uniforms");
        }

        void VulkanBackend::drawPrepared(const PreparedDraw &draw, bool useBackground, GeometryBindings &bindings)
        {
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            const bool cache = m_cacheGeometryBindings;
#else
            constexpr bool cache = false;
#endif
            auto *profile = m_alphaProfile.get();
            const auto &mesh = *draw.mesh;
            const auto depthOnly = mesh.skinned ? m_skinnedDepthPipeline : m_depthPipeline;
            const VkBuffer vertex = mesh.vertices.storage->buffer;
            auto vertexOffset = mesh.vertices.offset;
            uint32_t firstVertex = 0;
            if (m_bindVertexPages)
            {
                // makeMesh aligns each slice to its pipeline stride. Indexed
                // draws take a signed base vertex, including alpha replays.
                const auto base = mesh.skinned ? vertexOffset / sizeof(SkinVertex) : vertexOffset / sizeof(Vertex);
                if (base + mesh.vertexCount <= std::numeric_limits<int32_t>::max())
                {
                    firstVertex = static_cast<uint32_t>(base);
                    vertexOffset = 0;
                }
            }
            const bool cacheVertex = cache || m_bindVertexPages;
            if (cacheVertex && bindings.vertex == vertex && bindings.vertexOffset == vertexOffset)
            {
                if (profile)
                    ++profile->vertexBindsSkipped;
            }
            else
            {
                vkCmdBindVertexBuffers(m_cmd, 0, 1, &vertex, &vertexOffset);
                if (cacheVertex)
                {
                    bindings.vertex = vertex;
                    bindings.vertexOffset = vertexOffset;
                }
            }

            uint32_t firstIndex = 0;
            const bool indexed = bool(mesh.indices.storage);
            if (indexed)
            {
                const VkBuffer index = mesh.indices.storage->buffer;
                auto offset = mesh.indices.offset;
                if (cache)
                {
                    // HostArena aligns every slice to at least four bytes.
                    // Move the slice offset into the draw to share the page binding.
                    const auto base = offset / sizeof(uint32_t);
                    if (base + mesh.count <= std::numeric_limits<uint32_t>::max())
                    {
                        firstIndex = static_cast<uint32_t>(base);
                        offset = 0;
                    }
                }
                if (cache && bindings.index == index && bindings.indexOffset == offset)
                {
                    if (profile)
                        ++profile->indexBindsSkipped;
                }
                else
                {
                    vkCmdBindIndexBuffer(m_cmd, index, offset, VK_INDEX_TYPE_UINT32);
                    if (cache)
                    {
                        bindings.index = index;
                        bindings.indexOffset = offset;
                    }
                }
            }

            // The depth-only fragment specialization uses the same draw uniforms and layout.
            const auto uniforms = m_uniformSets[useBackground ? 1 : 0];
            if (cache && bindings.texture == draw.texture)
            {
                // All geometry pipelines use this layout, so updating set 1 preserves set 0.
                vkCmdBindDescriptorSets(m_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 1, 1, &uniforms, 1, &draw.uniformOffset);
                if (profile)
                    ++profile->textureRebindsSkipped;
            }
            else
            {
                const VkDescriptorSet sets[] = {draw.texture, uniforms};
                vkCmdBindDescriptorSets(m_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 2, sets, 1, &draw.uniformOffset);
                if (cache)
                    bindings.texture = draw.texture;
            }
            const auto phase = [&](VkPipeline pipeline, uint32_t first, uint32_t count) {
                if (cache && bindings.pipeline == pipeline)
                {
                    if (profile)
                        ++profile->pipelineBindsSkipped;
                }
                else
                {
                    vkCmdBindPipeline(m_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                    if (cache)
                        bindings.pipeline = pipeline;
                }
                if (indexed)
                    vkCmdDrawIndexed(m_cmd, count, 1, firstIndex + first, static_cast<int32_t>(firstVertex), 0);
                else
                    vkCmdDraw(m_cmd, count, 1, firstVertex + first, 0);
            };
            if (draw.alphaDepth != AlphaDepth::PerPrimitive)
            {
                // The nearest alpha-test pass overwrites any farther color we
                // reject by writing its depth first. LEQUAL keeps equal-depth
                // fragments in the original primitive order in the color pass.
                if (draw.alphaDepth == AlphaDepth::Prepass)
                    phase(depthOnly, 0, mesh.count);
                phase(draw.pipeline, 0, mesh.count);
                return;
            }
            // FB_ONLY sends all passing depth-test fragments to the colour
            // attachment, and only alpha-test passes to the depth attachment.
            const uint32_t triangles = mesh.count / 3u;
            const uint32_t groups = triangles - draw.alphaDrawsSaved;
            const bool pair = m_pairAlphaPhases && triangles > 1;
            if (profile)
            {
                auto &counts = profile->counters[mesh.skinned];
                ++counts.replayedDraws;
                counts.depthOnlyCalls += pair ? (groups + 1u) / 2u : triangles;
                counts.colorCalls += pair ? groups / 2u + 1u : triangles;
                profile->alphaDrawsSaved += draw.alphaDrawsSaved;
            }
            if (pair)
            {
                const auto drawPhase = [&](bool depth, uint32_t first, uint32_t count) {
                    phase(depth ? depthOnly : draw.pipeline, first, count);
                };
                // Within a group, disjoint sample coverage lets the phases
                // commute. Between groups the paired sequence preserves depth
                // and blending order even when their coverage overlaps.
                const auto merged = std::span<const AlphaGroup>(m_alphaGroups).subspan(draw.alphaGroupFirst, draw.alphaGroupCount);
                recordPairedAlphaPhases(triangles, merged, drawPhase);
                return;
            }
            for (uint32_t first = 0; first < mesh.count; first += 3)
            {
                phase(draw.pipeline, first, 3);
                phase(depthOnly, first, 3);
            }
        }

        void VulkanBackend::beginGeometry(VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D extent, float alpha,
                                          const float *clearRgb)
        {
            VkClearValue clear[2]{};
            if (clearRgb)
                std::copy_n(clearRgb, 3, clear[0].color.float32);
            clear[0].color.float32[3] = alpha;
            clear[1].depthStencil.depth = 1.0f;
            VkRenderPassBeginInfo info{};
            info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            info.renderPass = pass;
            info.framebuffer = framebuffer;
            info.renderArea.extent = extent;
            info.clearValueCount = static_cast<uint32_t>(std::size(clear));
            info.pClearValues = clear;
            vkCmdBeginRenderPass(m_cmd, &info, VK_SUBPASS_CONTENTS_INLINE);

            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, extent};
            vkCmdSetViewport(m_cmd, 0, 1, &viewport);
            vkCmdSetScissor(m_cmd, 0, 1, &scissor);
        }

        void VulkanBackend::useDepthForSampling(bool sampling)
        {
            transitionImage(m_cmd, m_target->depth, sampling ? kDepthAttachment : kDepthSample,
                            sampling ? kDepthSample : kDepthAttachment);
        }

        void VulkanBackend::recordReflection()
        {
            auto &target = *m_reflection;
            beginGeometry(m_renderPass, target.framebuffer, target.extent, 1.0f, m_fog.colour);
            GeometryBindings bindings;
            for (const auto &draw : m_prepared)
                if (draw.reflectionSource)
                    drawPrepared(draw, false, bindings);
            vkCmdEndRenderPass(m_cmd);
            transitionImage(m_cmd, target.color, kColorAttachment, kColorSample);
        }

        bool VulkanBackend::recordBackdrop()
        {
            beginGeometry(m_renderPass, m_backdrop->framebuffer, m_backdrop->extent, 1.0f, m_fog.clearColour);
            GeometryBindings bindings;
            for (const auto &draw : m_prepared)
                if (draw.background && !draw.reflectionSource)
                    drawPrepared(draw, false, bindings);
            vkCmdEndRenderPass(m_cmd);
            transitionImage(m_cmd, m_backdrop->color, kColorAttachment, kColorSample);
            if (!fogActive())
                return true;
            const auto &small = *m_backgroundSmall;
            FullscreenParams params;
#if !defined(__ANDROID__)
            // Match the desktop OpenGL footprint for the fixed-size bgEnd copy.
            const auto [w, h] = small.extent;
            const auto source = m_backdrop->extent;
            if (source.width > 2u * w || source.height > 2u * h)
            {
                params.mode = FullscreenMode::Downsample;
                params.values = {1.0f / w, 1.0f / h, 0.0f, 0.0f};
                params.count = source.width > 4u * w || source.height > 4u * h ? 4u : 2u;
            }
#endif
            return check(m_effects.draw(m_cmd, small.framebuffer, small.extent, m_backdrop->color.view, params), "reduce backdrop");
        }

        bool VulkanBackend::recordSoftShadows()
        {
            auto &target = *m_target;
            beginGeometry(m_shadowMaskPass, target.shadowFramebuffer, target.extent, 0.0f);
            const auto extracted = m_effects.resolveShadowStencil(m_cmd, m_white->view, true, 0.0f);
            vkCmdEndRenderPass(m_cmd);
            if (!check(extracted, "extract shadow stencil"))
                return false;
            transitionImage(m_cmd, *target.shadowMask, kColorAttachment, kColorSample);

            const auto &reduced = *target.shadowSmall[0];
            const auto &scratch = *target.shadowSmall[1];
            FullscreenParams params;
            if (const char *legacyBlur = legacyShadowBlur())
            {
                params.mode = FullscreenMode::ShadowReduce;
                if (!check(m_effects.draw(m_cmd, reduced.framebuffer, reduced.extent, target.shadowMask->view, params),
                           "reduce shadow mask"))
                    return false;

                const int rounds = std::atoi(legacyBlur);
                const float radius = target.extent.width / 512.0f;
                params.mode = FullscreenMode::BloomBlur;
                for (int i = 0; i < rounds; ++i)
                {
                    params.values = {radius / reduced.extent.width, 0.0f, 0.0f, 0.0f};
                    if (!check(m_effects.draw(m_cmd, scratch.framebuffer, scratch.extent, reduced.image.view, params),
                               "blur shadow mask horizontally"))
                        return false;
                    params.values = {0.0f, radius / reduced.extent.height, 0.0f, 0.0f};
                    if (!check(m_effects.draw(m_cmd, reduced.framebuffer, reduced.extent, scratch.image.view, params),
                               "blur shadow mask vertically"))
                        return false;
                }
            }
            else
            {
                const auto extent = target.extent;
                if (extent.width >= 2u * reduced.extent.width && extent.height >= 2u * reduced.extent.height)
                {
                    params.mode = FullscreenMode::Downsample;
                    params.values = {1.0f / reduced.extent.width, 1.0f / reduced.extent.height, 0.0f, 0.0f};
                    // Keep coverage when either axis exceeds two bilinear samples.
                    params.count = extent.width > 4u * reduced.extent.width ||
                                   extent.height > 4u * reduced.extent.height ? 4u : 2u;
                }
                if (!check(m_effects.draw(m_cmd, reduced.framebuffer, reduced.extent, target.shadowMask->view, params),
                           "sample the shadow mask") ||
                    !check(m_effects.draw(m_cmd, scratch.framebuffer, scratch.extent, reduced.image.view, {}),
                           "halve the shadow mask") ||
                    !check(m_effects.draw(m_cmd, reduced.framebuffer, reduced.extent, scratch.image.view, {}),
                           "enlarge the shadow mask"))
                    return false;
            }

            params.mode = FullscreenMode::ShadowComposite;
            params.values[0] = m_softShadowStrength;
            return check(m_effects.draw(m_cmd, target.effectFramebuffer, target.extent, reduced.image.view, params,
                                        true, FullscreenBlend::Over), "composite soft shadows");
        }

        bool VulkanBackend::recordDepthFog()
        {
            FullscreenParams params;
            params.mode = FullscreenMode::DepthFog;
            params.values = {m_fog.start, m_fog.width, 0, 0};
            params.count = static_cast<uint32_t>(m_fog.steps);
            useDepthForSampling(true);
            const auto result = m_effects.draw(m_cmd, m_target->effectFramebuffer, m_target->extent, m_backgroundSmall->image.view,
                                               params, true, FullscreenBlend::Over, m_target->sampledDepth());
            useDepthForSampling(false);
            return check(result, "composite depth fog");
        }

        bool VulkanBackend::recordDepthOfField()
        {
            const auto &small = *m_dofSmall;
            const auto extent = m_target->extent;
            FullscreenParams reduce;
#if !defined(__ANDROID__)
            if (extent.width >= 2u * small.extent.width && extent.height >= 2u * small.extent.height)
            {
                reduce.mode = FullscreenMode::Downsample;
                reduce.values = {1.0f / small.extent.width, 1.0f / small.extent.height, 0, 0};
                reduce.count = extent.width >= 4u * small.extent.width ||
                               extent.height >= 4u * small.extent.height ? 4u : 2u;
            }
#endif
            transitionImage(m_cmd, m_target->color, kColorAttachment, kColorSample);
            const auto result = m_effects.draw(m_cmd, small.framebuffer, small.extent, m_target->color.view, reduce);
            transitionImage(m_cmd, m_target->color, kColorSample, kColorAttachment);
            if (!check(result, "reduce depth-of-field image"))
                return false;
            if (m_dof.rounds > 0)
            {
                const auto &half = *m_dofHalf;
                if (!check(m_effects.draw(m_cmd, half.framebuffer, half.extent, small.image.view, {}), "halve depth-of-field image"))
                    return false;
                if (m_dof.rounds > 1)
                {
                    const auto &quarter = *m_dofQuarter;
                    if (!check(m_effects.draw(m_cmd, quarter.framebuffer, quarter.extent, half.image.view, {}), "reduce depth-of-field image to a quarter") ||
                        !check(m_effects.draw(m_cmd, half.framebuffer, half.extent, quarter.image.view, {}), "restore half-size depth-of-field image"))
                        return false;
                }
                if (!check(m_effects.draw(m_cmd, small.framebuffer, small.extent, half.image.view, {}), "expand depth-of-field image"))
                    return false;
            }
            FullscreenParams params;
            params.mode = FullscreenMode::DepthOfField;
            params.values = {m_dof.zA, m_dof.zB, 0, 0};
            params.count = static_cast<uint32_t>(m_dof.slices);
            params.focusZ = m_dof.focusZ;
            useDepthForSampling(true);
            const auto blended = m_effects.draw(m_cmd, m_target->effectFramebuffer, extent, small.image.view,
                                                params, true, FullscreenBlend::Over, m_target->sampledDepth());
            useDepthForSampling(false);
            return check(blended, "composite depth of field");
        }

        bool VulkanBackend::recordGlow()
        {
            const bool fog = fogActive();
            const auto extent = m_target->extent;
            beginGeometry(m_glowPass, m_target->glowFramebuffer, extent, 0.0f);
            GeometryBindings bindings;
            auto layer = std::lower_bound(m_prepared.begin(), m_prepared.end(), m_glow.order,
                                          [](const PreparedDraw &draw, uint32_t order) { return draw.order < order; });
            for (; layer != m_prepared.end() && layer->order == m_glow.order; ++layer)
                if (!layer->reflectionSource && (!fog || !layer->background))
                    drawPrepared(*layer, fog, bindings);
            vkCmdEndRenderPass(m_cmd);
            transitionImage(m_cmd, *m_target->glow, kColorAttachment, kColorSample);

            const auto &glow = m_glow;
            if (glow.amountB > 0.0f)
            {
                const auto reduce = [this](VkImageView source, VkExtent2D size, size_t output, float shift = 0.0f) {
                    FullscreenParams params;
                    params.mode = FullscreenMode::ShiftedCopy;
                    params.values = {shift / size.width, -shift / size.height, 0, 0};
                    const auto &target = *m_glowSmall[output];
                    return check(m_effects.draw(m_cmd, target.framebuffer, target.extent, source, params), "reduce glow layer");
                };
                const auto copy = [&](size_t source, size_t output, float shift = 0.0f) {
                    const auto &target = *m_glowSmall[source];
                    return reduce(target.image.view, target.extent, output, shift);
                };
                if (!reduce(m_target->glow->view, extent, 0))
                    return false;
                if (glow.rounds > 0)
                {
                    if (!copy(0, 1))
                        return false;
                    if (glow.rounds > 1)
                    {
                        if (!copy(1, 2))
                            return false;
                        if (glow.rounds > 2)
                            for (int i = 0; i <= glow.rounds; ++i)
                                if (!copy(2, 3, 0.5f) || !copy(3, 2, -0.5f))
                                    return false;
                        if (!copy(2, 1))
                            return false;
                    }
                    if (!copy(1, 0))
                        return false;
                }
            }

            const auto composite = [this, &glow, extent](VkImageView source, float amount) {
                FullscreenParams params;
                params.mode = FullscreenMode::Glow;
                params.values = {glow.tint[0], glow.tint[1], glow.tint[2], amount};
                return check(m_effects.draw(m_cmd, m_target->effectFramebuffer, extent, source,
                                             params, true, FullscreenBlend::Over), "composite glow");
            };
            return (!(glow.amountA > 0.0f) || composite(m_target->glow->view, glow.amountA)) &&
                   (!(glow.amountB > 0.0f) || composite(m_glowSmall[0]->image.view, glow.amountB));
        }

        bool VulkanBackend::recordBloom()
        {
            const auto extent = m_target->extent;
            const auto previous = m_history.bloomView(extent, m_bloomQuality.gs);
            const BloomDestination scene{m_target->effectFramebuffer, extent, m_target->sampledDepth(), m_white->view};
            const FullscreenTarget *history = nullptr;
            useDepthForSampling(true);
            const auto result = m_bloomPass.record(m_cmd, scene, m_bloom, m_bloomQuality, previous, history);
            useDepthForSampling(false);
            if (!check(result, "draw bloom"))
                return false;
            if (!history)
                return true;

            // A scratch output becomes temporal history only after submission.
            // Include the attachment write even for the GS 64 x 64 result,
            // which no pass samples before this copy.
            constexpr ImageUsage outputReady{VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT};
            transitionImage(m_cmd, history->image, outputReady, kTransferSource);
            m_history.recordBloom(m_cmd, history->image.image, history->extent, m_bloomQuality.gs);
            transitionImage(m_cmd, history->image, kTransferSource, kColorSample);
            return true;
        }

        bool VulkanBackend::recordScreenBlur(const ScreenBlur &blur)
        {
            const auto &target = *m_target;
            const auto &snapshot = *target.blurSnapshot;
            transitionImage(m_cmd, target.color, kColorAttachment, kTransferSource);
            discardColorForCopy(m_cmd, snapshot.image);
            copyColor(m_cmd, target.color.image, target.extent, snapshot);
            colorCopyReadyToSample(m_cmd, snapshot.image);
            transitionImage(m_cmd, target.color, kTransferSource, kColorAttachment);
            return check(m_effects.drawScreenBlur(m_cmd, target.effectFramebuffer, target.extent, snapshot.view, blur),
                         "composite screen blur");
        }

        bool VulkanBackend::recordFrame()
        {
            const bool fog = fogActive();
            const auto extent = m_target->extent;
            bool loaded = false;
            if (m_copyPlan.hasReflection())
                recordReflection();
            if (m_backdropPass && !recordBackdrop())
                return false;
            if (m_backdropPass && (!fog || showBackdrop()))
            {
                beginGeometry(m_renderPass, m_target->framebuffer, extent, 1.0f);
                vkCmdEndRenderPass(m_cmd);
#if defined(__ANDROID__)
                const auto source = m_backgroundSmall->image.view;
#else
                const auto source = m_backdrop->color.view;
#endif
                FullscreenParams copy;
                if (!fog)
                    copy.mode = FullscreenMode::ShiftedCopy;
                if (!check(m_effects.draw(m_cmd, m_target->effectFramebuffer, extent, source, copy, true), "lay backdrop behind scene"))
                    return false;
                loaded = true;
            }

            using DrawIterator = std::vector<PreparedDraw>::const_iterator;
            auto next = m_prepared.cbegin();
            const auto geometry = [&](DrawIterator end) {
                if (next == end && loaded)
                    return true;
                beginGeometry(loaded ? m_resumePass : m_renderPass, m_target->framebuffer, extent, 1.0f,
                              fog ? nullptr : m_fog.clearColour);
                loaded = true;
                GeometryBindings bindings;
                const PreparedDraw *pendingShadow = nullptr;
                const auto resolve = [&]() {
                    if (!pendingShadow)
                        return true;
                    const float strength = pendingShadow->shadowStrength;
                    pendingShadow = nullptr;
                    // The fullscreen resolve replaces the geometry pipeline and descriptors.
                    bindings = {};
                    return check(m_effects.resolveShadowStencil(m_cmd, m_white->view, false, strength),
                                 "composite hard shadows");
                };

                bool success = true;
                for (; next != end; ++next)
                {
                    if (next->reflectionSource || (m_backdropPass && next->background))
                        continue;
                    if (pendingShadow && next->order > pendingShadow->order && !resolve())
                    {
                        success = false;
                        break;
                    }
                    drawPrepared(*next, fog, bindings);
                    if (next->shadowVolume && m_softShadowOrder == 0)
                        pendingShadow = &*next;
                }
                success = success && resolve();
                vkCmdEndRenderPass(m_cmd);
                return success;
            };
            struct Event
            {
                uint32_t order;
                bool (VulkanBackend::*record)() = nullptr;
                const ScreenCapture *capture = nullptr;
                const ScreenBlur *blur = nullptr;
            };
            std::vector<Event> events;
            events.reserve(5 + m_copyPlan.captures().size() + m_blurs.size());
            if (dofActive())
                events.push_back({m_dof.order, &VulkanBackend::recordDepthOfField});
            if (fog && m_fog.steps > 0)
                events.push_back({m_fog.order, &VulkanBackend::recordDepthFog});
            if (m_softShadowOrder != 0)
                events.push_back({m_softShadowOrder, &VulkanBackend::recordSoftShadows});
            for (const auto &capture : m_copyPlan.captures())
                events.push_back({capture.order, nullptr, &capture});
            if (m_glow.enabled)
                events.push_back({m_glow.order, &VulkanBackend::recordGlow});
            if (m_bloom.enabled)
                events.push_back({m_bloom.order, &VulkanBackend::recordBloom});
            for (const auto &blur : m_blurs)
                events.push_back({blur.order, nullptr, nullptr, &blur});
            std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) { return a.order < b.order; });
            for (const auto &event : events)
            {
                if (!geometry(std::lower_bound(next, m_prepared.cend(), event.order,
                                               [](const PreparedDraw &draw, uint32_t order) { return draw.order < order; })))
                    return false;
                if (event.capture)
                {
                    transitionImage(m_cmd, m_target->color, kColorAttachment, kTransferSource);
                    m_screenColor.recordCapture(m_cmd, m_target->color.image, extent, *event.capture);
                    transitionImage(m_cmd, m_target->color, kTransferSource, kColorAttachment);
                }
                else if (event.blur)
                {
                    if (!recordScreenBlur(*event.blur))
                        return false;
                }
                else if (!(this->*event.record)())
                    return false;
                if (event.record == &VulkanBackend::recordGlow)
                    while (next != m_prepared.cend() && next->order == event.order)
                        ++next; // Layer was drawn apart on the same depth attachment.
            }
            if (!geometry(m_prepared.cend()))
                return false;
            transitionImage(m_cmd, m_target->color, kColorAttachment, kTransferSource);
            m_history.recordPrevious(m_cmd, m_target->color.image, extent);

            if (m_sink)
                return true;
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {extent.width, extent.height, 1};
            vkCmdCopyImageToBuffer(m_cmd, m_target->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_target->readback.buffer, 1, &copy);
            VkBufferMemoryBarrier readback{};
            readback.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            readback.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            readback.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            readback.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            readback.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            readback.buffer = m_target->readback.buffer;
            readback.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(m_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 0, nullptr, 1, &readback, 0, nullptr);
            return true;
        }

        void VulkanBackend::initializeGeometryTimestamps()
        {
            uint32_t count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(m_context.physicalDevice, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(m_context.physicalDevice, &count, families.data());
            if (m_context.graphicsQueueFamily >= count)
                return;
            const uint32_t bits = families[m_context.graphicsQueueFamily].timestampValidBits;
            if (!bits || !(m_context.properties.limits.timestampPeriod > 0.0f))
                return;

            VkQueryPoolCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = 2;
            VkQueryPool pool = VK_NULL_HANDLE;
            if (vkCreateQueryPool(m_context.device, &info, nullptr, &pool) != VK_SUCCESS)
                return;
            m_geometryTimestamps = pool;
            m_timestampMask = bits >= 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
            std::fputs("[vulkan] geometry GPU timestamps enabled\n", stderr);
        }

        void VulkanBackend::reportGeometryTimestamps()
        {
            const uint64_t frame = std::exchange(m_timestampFrame, 0);
            if (!frame)
                return;
            // The submission's existing fence has completed. Never wait for a
            // query or read it on the frame production path before that fence.
            std::array<uint64_t, 2> ticks{};
            if (vkGetQueryPoolResults(m_context.device, m_geometryTimestamps, 0, 2, sizeof(ticks), ticks.data(),
                                      sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            {
                const uint64_t elapsed = (ticks[1] - ticks[0]) & m_timestampMask;
                const double durationUs = double(elapsed) * m_context.properties.limits.timestampPeriod / 1000.0;
                std::fprintf(stderr, "[vulkan-gpu] frame=%llu geometry_us=%.3f\n",
                             static_cast<unsigned long long>(frame), durationUs);
            }
        }

        bool VulkanBackend::submitCommands()
        {
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &m_cmd;
            auto *profile = m_alphaProfile.get();
            const auto endCommands = [&] { return vkEndCommandBuffer(m_cmd); };
            const auto resetFence = [&] { return vkResetFences(m_context.device, 1, &m_finished); };

            uint64_t waitStart = 0;
#if defined(_WIN32)
            uint64_t waitCycles = 0;
#endif
            if (profile)
            {
                const uint64_t endStart = ps2_stats::nowUs();
                const bool finalized =
                    check(profile->measureHostStage(profile->submitEndCommandBuffer, endCommands), "finish geometry commands") &&
                    check(profile->measureHostStage(profile->submitResetFences, resetFence), "reset geometry fence");
                profile->submitEndResetUs = ps2_stats::nowUs() - endStart;
                if (!finalized)
                    return false;
#if defined(_WIN32)
                waitCycles = profile->threadCycles();
#endif
                waitStart = ps2_stats::nowUs();
            }
            else if (!check(endCommands(), "finish geometry commands") || !check(resetFence(), "reset geometry fence"))
                return false;

            uint64_t mutexAcquired = 0, driverStart = 0, driverEnd = 0;
#if defined(_WIN32)
            uint64_t mutexAcquiredCycles = 0;
#endif
            VkResult result;
            {
                const std::lock_guard lock(m_context.queueMutex);
                if (profile)
                {
                    mutexAcquired = ps2_stats::nowUs();
#if defined(_WIN32)
                    mutexAcquiredCycles = profile->threadCycles();
#endif
                    driverStart = ps2_stats::nowUs();
                }
                result = vkQueueSubmit(m_context.graphicsQueue, 1, &submit, m_finished);
                if (profile)
                {
                    driverEnd = ps2_stats::nowUs();
#if defined(_WIN32)
                    profile->submitCycles = profile->elapsedCycles(mutexAcquiredCycles);
#endif
                }
            }
            if (profile)
            {
                profile->submitQueueMutex.us = mutexAcquired - waitStart;
#if defined(_WIN32)
                if (waitCycles && mutexAcquiredCycles >= waitCycles)
                    profile->submitQueueMutex.cycles = mutexAcquiredCycles - waitCycles;
#endif
                profile->submitQueueWaitUs = driverStart - waitStart;
                profile->submitDriverUs = driverEnd - driverStart;
                profile->submitDriverBeginUs = driverStart;
            }
            if (!check(result, "submit geometry work"))
                return false;
            m_geometryInFlight = true;
            return true;
        }

        bool VulkanBackend::retireGeometry(AlphaProfile *profile)
        {
            if (m_deviceFailed)
                return false;
            if (!m_geometryInFlight)
                return true;
            const auto waitForGeometry = [&] {
                return vkWaitForFences(m_context.device, 1, &m_finished, VK_TRUE, UINT64_MAX);
            };
            VkResult result;
            if (profile)
            {
                profile->geometryFenceWaited = true;
                result = profile->measureHostStage(profile->geometryFence, waitForGeometry);
            }
            else
                result = waitForGeometry();
            if (!check(result, "wait for geometry work"))
            {
                deviceFailed();
                return false;
            }
            m_geometryInFlight = false;
            if (m_timestampFrame)
                reportGeometryTimestamps();
            const auto retireResources = [&](auto run) {
                if (std::exchange(m_commitHistory, false))
                    run(&AlphaProfile::Retirement::historyUs, [&] {
                        m_history.commitPrevious(m_commitBloom, m_commitGsBloom);
                    });
                run(&AlphaProfile::Retirement::submittedUploadsUs, [&] { m_submittedUploads.clear(); });
                run(&AlphaProfile::Retirement::frameMeshesUs, [&] { m_submittedFrameMeshes.clear(); });
                run(&AlphaProfile::Retirement::replacedMeshesUs, [&] { m_replacedMeshes.clear(); });
                if (m_deferTextureRelease)
                    run(&AlphaProfile::Retirement::deferTexturesUs, [&] {
                        for (auto &texture : m_replacedTextures)
                            deferTextureRelease(texture);
                    });
                run(&AlphaProfile::Retirement::replacedTexturesUs, [&] { m_replacedTextures.clear(); });
            };
            if (profile)
            {
                auto &retirement = profile->retirement;
                retirement.historyCommitted = m_commitHistory;
                retirement.submittedUploads = m_submittedUploads.size();
                retirement.frameMeshes = m_submittedFrameMeshes.size();
                retirement.replacedMeshes = m_replacedMeshes.size();
                retirement.replacedTextures = m_replacedTextures.size();
                const auto deferredBefore = m_deferredTextureCount;
                profile->measureHostStage(profile->retireCleanup, [&] {
                    retireResources([&](auto time, auto release) {
                        const uint64_t start = ps2_stats::nowUs();
                        release();
                        retirement.*time = ps2_stats::nowUs() - start;
                    });
                });
                retirement.deferredTextures = m_deferredTextureCount - deferredBefore;
            }
            else
                retireResources([](auto, auto release) { release(); });
            return true;
        }

        void VulkanBackend::publishReadback()
        {
            if (!check(m_target->readback.invalidate(), "invalidate geometry readback"))
                return;
            m_readbackScratch.resize(static_cast<size_t>(m_target->readback.size));
            std::memcpy(m_readbackScratch.data(), m_target->readback.data, m_readbackScratch.size());
            const std::lock_guard lock(m_output.mutex);
            m_output.pixels.swap(m_readbackScratch);
            m_output.width = m_target->extent.width;
            m_output.height = m_target->extent.height;
            ++m_output.revision;
        }

        void VulkanBackend::clearRecording()
        {
            m_drawOrder.clear();
            m_draws.clear();
            m_prepared.clear();
            m_alphaGroups.clear();
            m_skinPalettes.clear();
            m_skinColumns.clear();
            m_frameMeshes.clear();
            cancelFrameMesh();
            m_fog = {};
            m_bloom = {};
            m_blurs.clear();
            m_glow = {};
            m_dof = {};
        }

        void VulkanBackend::beginFrame()
        {
            if (!m_deviceFailed)
                clearRecording();
        }

        void VulkanBackend::endFrame(uint32_t width, uint32_t height)
        {
            auto *profile = m_alphaProfile.get();
            if (profile)
                profile->begin();
            if (!retireGeometry(profile))
            {
                if (profile)
                    profile->report(m_frame, false);
                return;
            }
            // Only retire shared command, descriptor and effect resources when
            // the next submission needs them. Upload preparation above can run
            // during the preceding submission.
            const bool held = std::exchange(m_hold, false) || m_skipNext;
            m_skipNext = false;
            const uint64_t prepareStart = profile ? ps2_stats::nowUs() : 0;
            if (profile)
                profile->retireUs = prepareStart - profile->time;
            m_backdropPass = fogActive();
#if !defined(__ANDROID__)
            if (!held && !m_backdropPass)
                m_backdropPass = std::any_of(m_draws.begin(), m_draws.end(), [](const Draw &draw) {
                    return draw.state.background && !draw.state.reflectionSource;
                });
#endif
            // A size the GPU cannot hold lowers the render scale from the next frame on.
            const bool targetReady = !held && width && height && createTarget({width, height});
#if defined(PS2X_HAVE_VULKAN)
            if (!held && width && height && !targetReady)
                native_renderer::detail::noteRenderTargetFailure(width, height);
#endif
            const bool drawReady = targetReady &&
                prepareEffects() && prepareScreenEffects();
            const uint64_t prepareDrawsStart = profile && drawReady ? ps2_stats::nowUs() : 0;
            const bool render = drawReady && prepareDraws();
            const uint64_t prepareEnd = profile ? ps2_stats::nowUs() : 0;
            if (profile)
            {
                profile->prepareUs = prepareEnd - prepareStart;
                if (drawReady)
                    profile->prepareDrawsUs = prepareEnd - prepareDrawsStart;
            }
#if defined(__ANDROID__)
            // Held frames and preparation failures cannot mark their full working set.
            if (render)
                trimTextureCache();
#endif
            if (m_sink)
                evictUnused();
            const uint64_t flushStart = profile ? ps2_stats::nowUs() : 0;
            const bool uploadsReady = !m_deviceFailed && std::all_of(m_uploads.begin(), m_uploads.end(), [this](const auto &upload) {
                return check(upload.source.storage->flush(), "flush geometry texture staging");
            });
            const uint64_t flushEnd = profile ? ps2_stats::nowUs() : 0;
            if (profile)
            {
                profile->evictUs = flushStart - prepareEnd;
                profile->stagingFlushUs = flushEnd - flushStart;
            }
            bool submitted = false;
            if (!m_deviceFailed && uploadsReady && (render || !m_uploads.empty()) &&
                check(vkResetCommandPool(m_context.device, m_commandPool, 0), "reset geometry command pool"))
            {
                VkCommandBufferBeginInfo begin{};
                begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                if (check(vkBeginCommandBuffer(m_cmd, &begin), "start geometry commands"))
                {
#if defined(_WIN32)
                    const uint64_t startCycles = profile ? profile->threadCycles() : 0;
#endif
                    const uint64_t recordStart = profile ? ps2_stats::nowUs() : 0;
                    if (profile)
                        profile->recordSetupUs = recordStart - flushEnd;
                    const bool timestamp = render && m_geometryTimestamps;
                    if (timestamp)
                    {
                        vkCmdResetQueryPool(m_cmd, m_geometryTimestamps, 0, 2);
                        vkCmdWriteTimestamp(m_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_geometryTimestamps, 0);
                    }
                    recordUploads();
                    const bool recorded = !render || recordFrame();
                    if (timestamp && recorded)
                        vkCmdWriteTimestamp(m_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_geometryTimestamps, 1);
                    const uint64_t recordEnd = profile ? ps2_stats::nowUs() : 0;
#if defined(_WIN32)
                    if (profile)
                        profile->recordCycles = profile->elapsedCycles(startCycles);
                    const uint64_t submitStart = profile && profile->sampleCpuCycles ? ps2_stats::nowUs() : recordEnd;
#else
                    const uint64_t submitStart = recordEnd;
#endif
                    submitted = recorded && submitCommands();
                    if (profile)
                    {
                        profile->recordUs = recordEnd - recordStart;
                        if (recorded)
                            profile->submitUs = ps2_stats::nowUs() - submitStart;
                    }
                    if (submitted)
                    {
                        if (timestamp)
                            m_timestampFrame = m_frame;
                        m_commitHistory = render;
                        m_commitBloom = m_bloom.enabled;
                        m_commitGsBloom = m_bloomQuality.gs;
                        if (m_sink)
                        {
                            m_uploads.swap(m_submittedUploads);
                            m_frameMeshes.swap(m_submittedFrameMeshes);
                            if (render)
                            {
                                // Presentation reads the image on the same
                                // queue, after the geometry's transfer barrier.
                                std::string error;
                                if (!m_sink->present({m_target->color.image, m_target->extent, kColorFormat, m_frame}, error))
                                {
                                    std::fprintf(stderr, "[vulkan] geometry frame sink: %s\n", error.c_str());
                                    bool failed = !m_sink->flushPresentations();
#if defined(SOTC_DESKTOP_VULKAN_WORKER)
                                    failed = failed || DesktopVulkanRenderWorker::frameTuning();
#endif
                                    if (failed)
                                        deviceFailed();
                                }
                            }
                        }
                        else if (retireGeometry())
                        {
                            m_uploads.clear();
                            if (render)
                                publishReadback();
                        }
                    }
                }
            }
            if (m_deferredTextureCount && !m_deviceFailed)
            {
                const uint64_t start = profile ? ps2_stats::nowUs() : 0;
                releaseDeferredTextures(2);
                if (profile)
                {
                    profile->releaseTexturesUs = ps2_stats::nowUs() - start;
                    profile->pendingTextureBytes = m_deferredTextureBytes;
                }
            }
            if (profile)
                profile->report(m_frame, submitted);
            // If the submission wait fails, keep command resources alive
            // until teardown attempts to idle the device.
            if (!m_deviceFailed)
            {
                clearRecording();
                ++m_frame;
                if (!m_sink)
                    evictUnused();
            }
        }

        void VulkanBackend::evictUnused()
        {
            if (!cacheEvictionDue())
                return;
            const uint64_t before = m_frame - kUnusedFrames;
            const auto sweep = [before](auto &cache, auto used, auto release) {
                for (auto it = cache.begin(); it != cache.end();)
                {
                    if (used(it->second) < before)
                    {
                        release(it->second);
                        it = cache.erase(it);
                    }
                    else
                        ++it;
                }
            };
            sweep(m_meshes, [](const Mesh &mesh) { return mesh.used; }, [this](const Mesh &) {
                if (m_alphaProfile)
                    ++m_alphaProfile->evictedMeshes;
            });
            sweep(m_textures, [](const auto &texture) { return texture->used; }, [this](auto &texture) {
                releaseCachedTexture(texture);
            });
        }

        void VulkanBackend::releaseCachedTexture(std::shared_ptr<Texture> &texture)
        {
#if defined(__ANDROID__)
            m_androidTextureCache.replace(texture->allocationBytes(), 0);
#endif
            if (m_deferTextureRelease)
                deferTextureRelease(texture);
            if (m_alphaProfile)
                ++m_alphaProfile->evictedTextures;
        }

#if defined(__ANDROID__)
        void VulkanBackend::trimTextureCache()
        {
            if (!m_androidTextureCache.shouldTrim(m_frame))
                return;
            // The preceding submission has retired and prepared draws and
            // uploads have already marked their textures with the current frame.
            AndroidTextureEvictions candidates(m_frame);
            for (const auto &[id, texture] : m_textures)
                candidates.consider(id, texture->used);
            size_t released = 0;
            for (const auto &candidate : candidates.oldestFirst())
            {
                if (m_androidTextureCache.atTarget())
                    break;
                const auto texture = m_textures.find(candidate.id);
                releaseCachedTexture(texture->second);
                m_textures.erase(texture);
                ++released;
            }
            m_androidTextureCache.finishTrim(m_frame, released);
        }
#endif

        void VulkanBackend::deferTextureRelease(std::shared_ptr<Texture> &texture)
        {
            const auto bytes = texture->allocationBytes();
            if (m_deferredTextureCount == m_deferredTextures.size() || bytes > kDeferredTextureBytes - m_deferredTextureBytes)
                return;
            // Eligibility is checked only after retirement of the last GPU use.
            // Keep descriptor slots available even while image destruction waits.
            texture->releasePersistentSets();
            const size_t tail = (m_deferredTextureHead + m_deferredTextureCount) % m_deferredTextures.size();
            m_deferredTextures[tail] = std::move(texture);
            ++m_deferredTextureCount;
            m_deferredTextureBytes += bytes;
        }

        void VulkanBackend::releaseDeferredTextures(size_t limit)
        {
            const size_t count = std::min(limit, m_deferredTextureCount);
            for (size_t i = 0; i < count; ++i)
            {
                auto &texture = m_deferredTextures[m_deferredTextureHead];
                m_deferredTextureBytes -= texture->allocationBytes();
                texture.reset();
                m_deferredTextureHead = (m_deferredTextureHead + 1) % m_deferredTextures.size();
            }
            m_deferredTextureCount -= count;
        }

        void VulkanBackend::finishFrames()
        {
            if (!m_sink)
                return;
            if (!m_sink->flushPresentations())
                deviceFailed();
            if (retireGeometry())
                check(m_context.waitIdle(), "finish Vulkan presentation");
        }

        bool VulkanBackend::resetStateFrame()
        {
            finishFrames();
            if (m_deviceFailed)
                return false;
            clearRecording();
            m_meshes.clear();
            m_textures.clear();
#if defined(__ANDROID__)
            m_androidTextureCache.reset();
#endif
            releaseDeferredTextures(m_deferredTextures.size());
            m_staticArena.reset();
            m_uploads.erase(std::remove_if(m_uploads.begin(), m_uploads.end(), [this](const auto &upload) {
                return upload.texture != m_white;
            }), m_uploads.end());
            m_hold = false;
            m_skipNext = true;
            return true;
        }
    }

    Backend *createVulkanBackend(const vulkan::ContextOptions &options, std::unique_ptr<vulkan::FrameSink> sink, std::string &error)
    {
        auto backend = std::make_unique<VulkanBackend>(std::move(sink));
        if (!backend->initialize(options, error))
            return nullptr;
#if defined(SOTC_DESKTOP_VULKAN_WORKER)
        const char *worker = std::getenv("SOTC_VULKAN_RENDER_WORKER");
        if (backend->canUseDesktopWorker() && worker && std::strcmp(worker, "1") == 0)
        {
            auto *renderer = backend.get();
            DesktopVulkanRenderWorker::Options workerOptions{
                renderer->maxTextureDimension(),
                [] { return tuning(); },
                [renderer](uint32_t offset) { return renderer->cacheEvictionDue(offset); },
                [](const FrameCounters &frame) {
                    auto &counters = frameCounters();
                    counters.renderUs += frame.renderUs;
                    counters.presentUs += frame.presentUs;
                    counters.waitUs += frame.waitUs;
                    counters.submitUs += frame.submitUs;
                    counters.renderWorker = frame.renderWorker;
                    counters.renderThread = frame.renderThread;
                },
                [renderer] { renderer->failDesktopWorker(); },
                [renderer] { return renderer->desktopWorkerFailed(); }
            };
#if defined(_WIN32)
            workerOptions.initializeThread = [] {
                ps2_load::setThreadSlot(ps2_load::kRender);
                const char *priority = std::getenv("SOTC_VULKAN_WORKER_PRIORITY");
                if (priority && std::strcmp(priority, "1") == 0 &&
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL))
                    std::fputs("[graphics] Vulkan worker above-normal priority enabled\n", stderr);
            };
#endif
            workerOptions.uploadIndexedFrameMesh = [renderer](uint64_t id, const Vertex *vertices, uint32_t count,
                                                              const uint32_t *indices, uint32_t indexCount) {
                renderer->uploadFrameMesh(id, vertices, count, indices, indexCount);
            };
            const char *transfer = std::getenv("SOTC_VULKAN_DRAW_TRANSFER");
            if (transfer && std::strcmp(transfer, "1") == 0)
            {
                workerOptions.endFrameWithDraws = [renderer](std::vector<Draw> &draws, uint32_t width, uint32_t height) {
                    renderer->endFrameWithDraws(draws, width, height);
                };
                std::fputs("[graphics] Vulkan draw ownership transfer enabled\n", stderr);
            }
            const char *queue = std::getenv("SOTC_VULKAN_WORKER_QUEUE");
            workerOptions.boundedQueue = queue && std::strcmp(queue, "1") == 0;
            if (workerOptions.boundedQueue)
                std::fputs("[graphics] Vulkan bounded render queue enabled\n", stderr);
            auto result = std::make_unique<DesktopVulkanRenderWorker>(std::move(backend), std::move(workerOptions));
            std::fputs("[graphics] Vulkan desktop render worker enabled\n", stderr);
            return result.release();
        }
#endif
        return backend.release();
    }

    Backend *createVulkanBackend(std::string &error)
    {
        return createVulkanBackend({}, nullptr, error);
    }

    Backend *createVulkanBackend()
    {
        std::string error;
        Backend *backend = createVulkanBackend(error);
        if (!backend)
            std::fprintf(stderr, "[vulkan] %s\n", error.c_str());
        return backend;
    }
}
