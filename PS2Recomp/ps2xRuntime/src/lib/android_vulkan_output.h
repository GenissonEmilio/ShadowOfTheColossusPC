#pragma once

#include "../../platform/android/raylib_presentation.h"
#include "android_vulkan_upload.h"
#include "native/vulkan/vk_backend.h"
#include "native/vulkan/vk_presenter.h"
#include "native/vulkan/vk_surface_android.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_android_runtime.h"
#include "runtime/ps2_stats.h"

#include <android/log.h>
#include <algorithm>

namespace ps2x::android
{
    // Android lifecycle callbacks run on the host thread. The guest submits
    // the game image. Window, swapchain and surface state use the same lock.
    class AndroidVulkanOutput final : public native_renderer::vulkan::FrameSink
    {
    public:
        struct Status
        {
            std::atomic<bool> frameReady{false};
            std::atomic<bool> failed{false};
        };

        AndroidVulkanOutput(ANativeWindow *window, bool resumed, std::shared_ptr<Status> status)
            : status_(std::move(status))
        {
            setWindow(window);
            setResumed(resumed);
        }

        ~AndroidVulkanOutput() override
        {
            const std::lock_guard lock(mutex_);
            releasePresentation();
        }

        bool initialize(native_renderer::vulkan::Context &context, std::string &error) override
        {
            const std::lock_guard lock(mutex_);
            context_ = &context;
            if (!surface_.presentableWindow())
            {
                releasePresentation();
                return true;
            }
            const std::lock_guard queueLock(context_->queueMutex);
            presenterReady_ = presenter_.initialize(context, error);
            return presenterReady_;
        }

        void setWindow(ANativeWindow *window)
        {
            const std::lock_guard lock(mutex_);
            surface_.setWindow(window, [this] { releasePresentation(); });
            retriedLostSurface_ = false;
        }

        void setResumed(bool resumed)
        {
            const std::lock_guard lock(mutex_);
            surface_.setResumed(resumed, [this] { releasePresentation(); });
            if (resumed)
                retriedLostSurface_ = false;
        }

        void deviceFailed() override
        {
            status_->failed.store(true, std::memory_order_release);
        }

        void setFallbackActive(bool active)
        {
            if (fallbackActive_.load(std::memory_order_relaxed) == active)
                return;
            const std::lock_guard lock(mutex_);
            fallbackActive_.store(active, std::memory_order_relaxed);
            fallbackVisible_ = false;
            refreshFallback_ = false;
            status_->frameReady.store(false, std::memory_order_release);
            lastAcceptedUs_ = 0;
            frameGapsUs_.clear();
        }

        bool presentFallback(std::span<const uint8_t> rgba, VkExtent2D size, float aspect)
        {
            using namespace native_renderer::vulkan;
            const std::lock_guard lock(mutex_);
            if (!fallbackActive_.load(std::memory_order_relaxed))
                return false;
            const auto extent = surface_.extent();
            if (!extent.width || !extent.height || paused() || status_->failed.load(std::memory_order_relaxed))
                return true;

            std::string error;
            PresentResult result = PresentResult::Failed;
            {
                const std::lock_guard queueLock(context_->queueMutex);
                if (initializePresentation(error))
                {
                    if (!fallbackUpload_)
                        fallbackUpload_ = std::make_unique<AndroidVulkanUpload>(*context_);
                    const VkResult uploaded = fallbackUpload_->upload(rgba, size);
                    if (uploaded == VK_SUCCESS)
                    {
                        fallbackAspect_ = aspect;
                        auto source = fallbackUpload_->image();
                        source.aspectRatio = aspect;
                        result = presenter_.present(source, extent, error);
                    }
                    else
                        error = "Vulkan GS upload failed (VkResult " + std::to_string(uploaded) + ")";
                }
            }
            if (!finishPresent(result, false))
                __android_log_print(ANDROID_LOG_ERROR, "ps2x", "Vulkan GS presentation failed: %s", error.c_str());
            return true;
        }

        void redrawFallback()
        {
            using namespace native_renderer::vulkan;
            if (!fallbackActive_.load(std::memory_order_relaxed))
                return;
            const std::lock_guard lock(mutex_);
            if (!refreshFallback_ || !fallbackUpload_ ||
                paused() || status_->failed.load(std::memory_order_relaxed))
                return;
            const auto extent = surface_.extent();
            auto source = fallbackUpload_->image();
            if (!extent.width || !extent.height || !source.image)
                return;

            source.aspectRatio = fallbackAspect_;
            std::string error;
            PresentResult result = PresentResult::Failed;
            {
                const std::lock_guard queueLock(context_->queueMutex);
                if (initializePresentation(error))
                    result = presenter_.present(source, extent, error);
            }
            if (!finishPresent(result, false))
                __android_log_print(ANDROID_LOG_ERROR, "ps2x", "Vulkan GS redraw failed: %s", error.c_str());
        }

        bool present(const native_renderer::vulkan::GeometryFrame &frame, std::string &error) override
        {
            using namespace native_renderer::vulkan;
            const std::lock_guard lock(mutex_);
            const auto extent = surface_.extent();
            if (!extent.width || !extent.height || paused() || status_->failed.load(std::memory_order_relaxed) ||
                fallbackActive_.load(std::memory_order_relaxed))
                return true;

            PresentResult result = PresentResult::Failed;
            const bool logTiming = native_renderer::tuning().frameLog;
            const auto start = logTiming ? native_renderer::nowUs() : 0;
            {
                const std::lock_guard queueLock(context_->queueMutex);
                if (initializePresentation(error))
                {
                    PresentImage source{frame.image, frame.format, frame.extent};
                    const float widescreen = activeWidescreenAspect();
                    source.aspectRatio = widescreen > 0.0f ? widescreen : kOriginalAspect;
                    result = presenter_.present(source, extent, error);
                }
            }
            if (logTiming)
                native_renderer::frameCounters().presentUs += native_renderer::nowUs() - start;

            return finishPresent(result, true);
        }

    private:
        bool finishPresent(native_renderer::vulkan::PresentResult result, bool native)
        {
            using native_renderer::vulkan::PresentResult;
            if (result == PresentResult::Presented)
            {
                if (native)
                {
                    if (native_renderer::detail::androidFrameStatsEnabled())
                        recordAcceptedPresent();
                    if (!status_->frameReady.exchange(true, std::memory_order_release))
                        __android_log_print(ANDROID_LOG_INFO, "ps2x", "Vulkan game image presented at %ux%u",
                                            presenter_.extent().width, presenter_.extent().height);
                }
                else
                {
                    if (!fallbackVisible_)
                        __android_log_print(ANDROID_LOG_INFO, "ps2x", "Vulkan GS image presented at %ux%u",
                                            presenter_.extent().width, presenter_.extent().height);
                    fallbackVisible_ = true;
                    refreshFallback_ = false;
                }
                retriedLostSurface_ = false;
                return true;
            }
            if (result == PresentResult::Deferred)
            {
                if (!native)
                    refreshFallback_ = true;
                return true;
            }
            if (result == PresentResult::SurfaceLost && !retriedLostSurface_)
            {
                releasePresentation();
                retriedLostSurface_ = true;
                if (!native)
                    refreshFallback_ = true;
                return true;
            }

            deviceFailed();
            return false;
        }

        // These samples mark successful queue presents. The compositor can
        // display them later, so the gaps measure WSI submissions.
        void recordAcceptedPresent()
        {
            const uint64_t now = ps2_stats::nowUs();
            ++acceptedTotal_;
            if (lastAcceptedUs_)
                frameGapsUs_.push_back(now - lastAcceptedUs_);
            else
                statsStartUs_ = now;
            lastAcceptedUs_ = now;

            const uint64_t elapsed = now - statsStartUs_;
            if (elapsed < 5'000'000u)
                return;
            std::sort(frameGapsUs_.begin(), frameGapsUs_.end());
            const auto percentileMs = [this](size_t percentile)
            {
                const size_t rank = (frameGapsUs_.size() * percentile + 99u) / 100u;
                return frameGapsUs_[rank - 1] / 1000.0;
            };
            __android_log_print(ANDROID_LOG_INFO, "ps2x",
                "[android:vulkan-present] acceptedFps=%.2f gapP95Ms=%.2f gapP99Ms=%.2f accepted=%zu total=%llu vblank=%llu",
                frameGapsUs_.size() * 1'000'000.0 / elapsed, percentileMs(95), percentileMs(99), frameGapsUs_.size(),
                static_cast<unsigned long long>(acceptedTotal_),
                static_cast<unsigned long long>(ps2_stats::vblanks.load(std::memory_order_relaxed)));
            frameGapsUs_.clear();
            statsStartUs_ = now;
        }

        bool initializePresentation(std::string &error)
        {
            if (presenterReady_)
                return true;

            VkSurfaceKHR surface = VK_NULL_HANDLE;
            VkResult result = native_renderer::vulkan::AndroidSurface::create(
                context_->instance, surface_.presentableWindow(), &surface);
            if (result != VK_SUCCESS)
            {
                error = "Vulkan Android surface creation failed (VkResult " + std::to_string(result) + ")";
                return false;
            }
            context_->replaceSurface(surface);
            VkBool32 supported = VK_FALSE;
            result = vkGetPhysicalDeviceSurfaceSupportKHR(context_->physicalDevice,
                context_->presentQueueFamily, surface, &supported);
            if (result != VK_SUCCESS || !supported)
            {
                error = "The Vulkan queue cannot present to the replacement Android surface (VkResult " +
                        std::to_string(result) + ")";
                return false;
            }
            presenterReady_ = presenter_.initialize(*context_, error);
            return presenterReady_;
        }

        // The caller holds mutex_. Presenter::shutdown waits for device work.
        void releasePresentation()
        {
            status_->frameReady.store(false, std::memory_order_release);
            refreshFallback_ = refreshFallback_ || fallbackVisible_;
            fallbackVisible_ = false;
            lastAcceptedUs_ = 0;
            frameGapsUs_.clear();
            if (!context_)
                return;
            const std::lock_guard queueLock(context_->queueMutex);
            presenter_.shutdown();
            context_->replaceSurface(VK_NULL_HANDLE);
            presenterReady_ = false;
        }

        std::shared_ptr<Status> status_;
        std::mutex mutex_;
        native_renderer::vulkan::AndroidSurface surface_;
        native_renderer::vulkan::Context *context_ = nullptr;
        native_renderer::vulkan::Presenter presenter_;
        std::unique_ptr<AndroidVulkanUpload> fallbackUpload_;
        std::vector<uint64_t> frameGapsUs_;
        uint64_t acceptedTotal_ = 0;
        uint64_t lastAcceptedUs_ = 0;
        uint64_t statsStartUs_ = 0;
        float fallbackAspect_ = 0.0f;
        std::atomic<bool> fallbackActive_{true};
        bool presenterReady_ = false;
        bool retriedLostSurface_ = false;
        bool fallbackVisible_ = false;
        bool refreshFallback_ = false;
    };
}
