#include "vk_presenter.h"
#include "vk_context.h"
#include "runtime/ps2_thread_load.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <new>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace native_renderer::vulkan
{
    namespace
    {
        constexpr uint64_t kAcquireTimeoutNs = 33'000'000;
        constexpr VkImageSubresourceRange kColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        constexpr VkImageSubresourceLayers kColorLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

        constexpr VkFormat kDisplayFormats[] = {
            VK_FORMAT_B8G8R8A8_UNORM,
            VK_FORMAT_R8G8B8A8_UNORM,
            VK_FORMAT_A8B8G8R8_UNORM_PACK32,
            VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_A8B8G8R8_SRGB_PACK32,
        };

        VkResult report(VkResult result, const char *operation, std::string &error)
        {
            error = std::string(operation) + " failed (VkResult " + std::to_string(result) + ")";
            return result;
        }

        PresentResult presentFailure(VkResult result)
        {
            if (result == VK_ERROR_SURFACE_LOST_KHR)
                return PresentResult::SurfaceLost;
            if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_TIMEOUT || result == VK_NOT_READY)
                return PresentResult::Deferred;
            return PresentResult::Failed;
        }

        bool sameExtent(VkExtent2D a, VkExtent2D b)
        {
            return a.width == b.width && a.height == b.height;
        }

        VkResult choosePresentMode(const Context &context, bool vsync, VkPresentModeKHR &mode)
        {
            mode = VK_PRESENT_MODE_FIFO_KHR;
            if (vsync)
                return VK_SUCCESS;

            std::vector<VkPresentModeKHR> modes;
            VkResult result;
            do
            {
                uint32_t count = 0;
                result = vkGetPhysicalDeviceSurfacePresentModesKHR(context.physicalDevice, context.surface, &count, nullptr);
                if (result != VK_SUCCESS || count == 0)
                    return result;
                modes.resize(count);
                result = vkGetPhysicalDeviceSurfacePresentModesKHR(context.physicalDevice, context.surface, &count, modes.data());
                modes.resize(count);
            } while (result == VK_INCOMPLETE);
            if (result != VK_SUCCESS)
                return result;

            for (const auto preferred : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
            {
                if (std::find(modes.begin(), modes.end(), preferred) != modes.end())
                {
                    mode = preferred;
                    break;
                }
            }
            return VK_SUCCESS;
        }

        bool validImageExtent(VkExtent2D extent)
        {
            return extent.width != 0 && extent.height != 0 &&
                   extent.width <= INT32_MAX && extent.height <= INT32_MAX;
        }

        VkImageMemoryBarrier imageBarrier(VkImage image, VkImageLayout before, VkImageLayout after,
                                          VkAccessFlags sourceAccess, VkAccessFlags destinationAccess)
        {
            VkImageMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = sourceAccess;
            barrier.dstAccessMask = destinationAccess;
            barrier.oldLayout = before;
            barrier.newLayout = after;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = kColorRange;
            return barrier;
        }

        VkResult chooseFormat(const Context &context, VkFormat source, VkFormat &format,
                              bool &canBlit, VkFilter &filter)
        {
            std::vector<VkSurfaceFormatKHR> formats;
            VkResult result;
            do
            {
                uint32_t count = 0;
                result = vkGetPhysicalDeviceSurfaceFormatsKHR(context.physicalDevice, context.surface, &count, nullptr);
                if (result != VK_SUCCESS)
                    return result;
                if (count == 0)
                    return VK_ERROR_FORMAT_NOT_SUPPORTED;
                formats.resize(count);
                result = vkGetPhysicalDeviceSurfaceFormatsKHR(context.physicalDevice, context.surface, &count, formats.data());
                formats.resize(count);
            } while (result == VK_INCOMPLETE);
            if (result != VK_SUCCESS)
                return result;

            VkFormatProperties sourceProperties{};
            vkGetPhysicalDeviceFormatProperties(context.physicalDevice, source, &sourceProperties);
            VkFormat copyFormat = VK_FORMAT_UNDEFINED;
            for (VkFormat candidate : kDisplayFormats)
            {
                const auto advertised = std::find_if(formats.begin(), formats.end(), [candidate](const VkSurfaceFormatKHR &surfaceFormat) {
                    return surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                           (surfaceFormat.format == candidate || surfaceFormat.format == VK_FORMAT_UNDEFINED);
                });
                if (advertised == formats.end())
                    continue;

                VkFormatProperties destinationProperties{};
                vkGetPhysicalDeviceFormatProperties(context.physicalDevice, candidate, &destinationProperties);
                if ((sourceProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
                    (destinationProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
                {
                    format = candidate;
                    canBlit = true;
                    filter = (sourceProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                       ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                    return VK_SUCCESS;
                }
                if (candidate == source)
                    copyFormat = candidate;
            }

            format = copyFormat;
            canBlit = false;
            return copyFormat == VK_FORMAT_UNDEFINED ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
        }

        VkCompositeAlphaFlagBitsKHR chooseCompositeAlpha(VkCompositeAlphaFlagsKHR supported)
        {
            constexpr VkCompositeAlphaFlagBitsKHR modes[] = {
                VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            };
            for (VkCompositeAlphaFlagBitsKHR mode : modes)
                if (supported & mode)
                    return mode;
            return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        }

        void recordTransfer(VkCommandBuffer commands, const PresentImage &source, VkImage target,
                            VkExtent2D targetExtent, const VkRect2D &destination, bool copy, VkFilter filter)
        {
            const bool transferReady = source.layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
                source.stage == VK_PIPELINE_STAGE_TRANSFER_BIT && source.access == VK_ACCESS_TRANSFER_READ_BIT;
            if (!transferReady)
            {
                const auto sourceToTransfer = imageBarrier(source.image, source.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                           source.access, VK_ACCESS_TRANSFER_READ_BIT);
                vkCmdPipelineBarrier(commands, source.stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     0, nullptr, 0, nullptr, 1, &sourceToTransfer);
            }

            // The acquire semaphore is waited at TRANSFER, including this transition.
            const auto targetToTransfer = imageBarrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                       0, VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &targetToTransfer);

            if (destination.offset.x != 0 || destination.offset.y != 0 || !sameExtent(destination.extent, targetExtent))
            {
                const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
                vkCmdClearColorImage(commands, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &kColorRange);
                const auto clearFinished = imageBarrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     0, nullptr, 0, nullptr, 1, &clearFinished);
            }

            if (copy)
            {
                VkImageCopy region{};
                region.srcSubresource = kColorLayers;
                region.dstSubresource = kColorLayers;
                region.dstOffset = {destination.offset.x, destination.offset.y, 0};
                region.extent = {source.extent.width, source.extent.height, 1};
                vkCmdCopyImage(commands, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            }
            else
            {
                VkImageBlit region{};
                region.srcSubresource = kColorLayers;
                region.srcOffsets[1] = {static_cast<int32_t>(source.extent.width), static_cast<int32_t>(source.extent.height), 1};
                region.dstSubresource = kColorLayers;
                region.dstOffsets[0] = {destination.offset.x, destination.offset.y, 0};
                region.dstOffsets[1] = {
                    destination.offset.x + static_cast<int32_t>(destination.extent.width),
                    destination.offset.y + static_cast<int32_t>(destination.extent.height), 1,
                };
                vkCmdBlitImage(commands, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, filter);
            }

            if (!transferReady)
            {
                const auto restoreSource = imageBarrier(source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source.layout,
                                                        VK_ACCESS_TRANSFER_READ_BIT, source.access);
                vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, source.stage, 0,
                                     0, nullptr, 0, nullptr, 1, &restoreSource);
            }

            const auto targetToPresent = imageBarrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                                      VK_ACCESS_TRANSFER_WRITE_BIT, 0);
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &targetToPresent);
        }
    }

    struct Presenter::PresentStages
    {
        uint64_t frameId;
        PresentPacer::TimePoint begin, drainEnd, fenceBegin, fenceEnd, acquireBegin, acquireEnd, recordEnd;
        PresentPacer::TimePoint submitLock, submitBegin, submitEnd, presentLock, driverBegin, driverEnd;
        VkResult acquireResult, presentResult;
        PresentResult result;
    };

    void Presenter::writeStages() const
    {
        if (stages_.empty())
            return;
        std::FILE *file = std::fopen("vulkan-present-stages.csv", "w");
        if (!file)
        {
            std::fputs("[vulkan] could not open presentation stages trace\n", stderr);
            return;
        }
        auto us = [](PresentPacer::TimePoint time) -> long long {
            return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
        };
        bool ok = std::fputs("frame_id,present_begin_us,drain_end_us,fence_begin_us,fence_end_us,"
                             "acquire_begin_us,acquire_end_us,acquire_result,record_end_us,submit_lock_us,"
                             "submit_begin_us,submit_end_us,present_lock_us,driver_begin_us,driver_end_us,"
                             "present_result,result\n", file) >= 0;
        for (const auto &s : stages_)
        {
            if (!ok)
                break;
            const auto acquire = s.acquireEnd == PresentPacer::TimePoint{} ? "" : std::to_string(s.acquireResult);
            const auto present = s.driverEnd == PresentPacer::TimePoint{} ? "" : std::to_string(s.presentResult);
            ok = std::fprintf(file, "%llu,%lld,%lld,%lld,%lld,%lld,%lld,%s,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%s,%d\n",
                              static_cast<unsigned long long>(s.frameId), us(s.begin), us(s.drainEnd), us(s.fenceBegin),
                              us(s.fenceEnd), us(s.acquireBegin), us(s.acquireEnd), acquire.c_str(), us(s.recordEnd),
                              us(s.submitLock), us(s.submitBegin), us(s.submitEnd), us(s.presentLock), us(s.driverBegin),
                              us(s.driverEnd), present.c_str(), static_cast<int>(s.result)) >= 0;
        }
        if (std::fclose(file) != 0 || !ok)
            std::fputs("[vulkan] could not write presentation stages trace\n", stderr);
    }

    struct Presenter::PresentTiming
    {
        PresentPacer::TimePoint ready, deadline, dispatch, driverBegin, driverEnd, callbackBegin, callbackEnd;
        PresentResult result;
        bool drained;
    };

    class Presenter::Pacing
    {
    public:
        Pacing(Presenter &presenter, PresentCallback callback, bool recover)
            : presenter_(presenter), callback_(std::move(callback)), pacer_(recover),
              samples_(makeTrace()), thread_([this] { run(); }) {}

        ~Pacing()
        {
            drain();
            {
                const std::lock_guard lock(mutex_);
                stopping_ = true;
                wake();
            }
            thread_.join();
            writeTrace();
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
            if (timer_)
                CloseHandle(timer_);
            if (wakeEvent_)
                CloseHandle(wakeEvent_);
#endif
        }

        void enqueue(PreparedPresent present)
        {
            const std::lock_guard lock(mutex_);
            pending_ = present;
            ready_ = PresentPacer::Clock::now();
            deadline_ = pacer_.deadline(ready_);
            condition_.notify_one();
        }

        void drain()
        {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [this] { return !presenting_; });
            if (!pending_)
                return;

            // A following acquire or rebuild needs the swapchain. If the
            // timer is still armed, send this image now on the caller thread.
            const PreparedPresent present = *pending_;
            pending_.reset();
            wake();
            lock.unlock();
            send(present, true);
        }

        void reset() { pacer_.reset(); }

    private:
        void wake()
        {
            condition_.notify_all();
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
            if (wakeEvent_)
                SetEvent(wakeEvent_);
#endif
        }

        void waitUntil(std::unique_lock<std::mutex> &lock, PresentPacer::TimePoint deadline)
        {
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
            if (timer_ && wakeEvent_)
            {
                using TimerTick = std::chrono::duration<int64_t, std::ratio<1, 10000000>>;
                const auto remaining = deadline - PresentPacer::Clock::now();
                if (remaining <= PresentPacer::Clock::duration::zero())
                    return;
                LARGE_INTEGER due{};
                due.QuadPart = -std::chrono::ceil<TimerTick>(remaining).count();
                if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
                {
                    const HANDLE handles[] = {wakeEvent_, timer_};
                    lock.unlock();
                    const DWORD result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                    lock.lock();
                    if (result != WAIT_FAILED)
                        return;
                }
            }
#endif
            condition_.wait_until(lock, deadline);
        }

        static constexpr size_t maxSamples = 131072;

        static std::vector<PresentTiming> makeTrace()
        {
            std::vector<PresentTiming> samples;
            const char *option = std::getenv("SOTC_VULKAN_PACING_TRACE");
            if (option && option[0] == '1' && option[1] == '\0')
            {
                try
                {
                    samples.reserve(maxSamples);
                }
                catch (const std::bad_alloc &)
                {
                    std::fputs("[vulkan] could not allocate pacing trace\n", stderr);
                }
            }
            return samples;
        }

        void writeTrace() const
        {
            if (samples_.empty())
                return;
            std::FILE *file = std::fopen("vulkan-pacing.csv", "w");
            if (!file)
            {
                std::fputs("[vulkan] could not open pacing trace\n", stderr);
                return;
            }
            auto us = [](PresentPacer::TimePoint time) -> long long {
                return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
            };
            bool ok = std::fputs("ready_us,deadline_us,dispatch_us,driver_begin_us,driver_end_us,"
                                 "callback_begin_us,callback_end_us,drained,result\n", file) >= 0;
            for (const auto &s : samples_)
            {
                if (!ok)
                    break;
                ok = std::fprintf(file, "%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d,%d\n",
                                  us(s.ready), us(s.deadline), us(s.dispatch), us(s.driverBegin), us(s.driverEnd),
                                  us(s.callbackBegin), us(s.callbackEnd), s.drained, static_cast<int>(s.result)) >= 0;
            }
            if (std::fclose(file) != 0 || !ok)
                std::fputs("[vulkan] could not write pacing trace\n", stderr);
        }

        void send(const PreparedPresent &present, bool drained)
        {
            // drain() completes the previous send before the next enqueue can update ready_ or deadline_.
            PresentTiming *timing = nullptr;
            if (samples_.capacity() && samples_.size() < maxSamples)
            {
                timing = &samples_.emplace_back();
                timing->ready = ready_;
                timing->deadline = deadline_;
                timing->dispatch = PresentPacer::Clock::now();
                timing->drained = drained;
            }
            const PresentResult result = presenter_.presentPrepared(present, nullptr, timing);
            if (present.stages)
                present.stages->result = result;
            if (result != PresentResult::Presented)
                pacer_.reset();
            if (timing)
            {
                timing->result = result;
                timing->callbackBegin = PresentPacer::Clock::now();
            }
            callback_(result, presenter_.presentMode_);
            if (timing)
                timing->callbackEnd = PresentPacer::Clock::now();
        }

        void run()
        {
            ps2_load::setThreadSlot(ps2_load::kPresent);
            std::unique_lock lock(mutex_);
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
            wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE);
#endif
            for (;;)
            {
                condition_.wait(lock, [this] { return stopping_ || pending_.has_value(); });
                if (stopping_)
                    return;
                if (PresentPacer::Clock::now() < deadline_)
                {
                    waitUntil(lock, deadline_);
                    continue;
                }

                const PreparedPresent present = *pending_;
                pending_.reset();
                presenting_ = true;
                lock.unlock();
                send(present, false);
                lock.lock();
                presenting_ = false;
                condition_.notify_all();
            }
        }

        Presenter &presenter_;
        PresentCallback callback_;
        std::mutex mutex_;
        std::condition_variable condition_;
        PresentPacer pacer_;
        std::optional<PreparedPresent> pending_;
        std::vector<PresentTiming> samples_;
        PresentPacer::TimePoint ready_{}, deadline_{};
        bool presenting_ = false;
        bool stopping_ = false;
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
        HANDLE wakeEvent_ = nullptr;
        HANDLE timer_ = nullptr;
#endif
        std::thread thread_;
    };

    Presenter::Presenter() = default;

    Presenter::~Presenter()
    {
        shutdown();
    }

    bool Presenter::initialize(const Context &context, std::string &error)
    {
        shutdown();
        error.clear();
        if (!context.device || !context.surface || !context.graphicsQueue || !context.presentQueue)
        {
            error = "Vulkan presentation requires a live device and surface";
            return false;
        }
        context_ = &context;

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = context.graphicsQueueFamily;
        VkResult result = vkCreateCommandPool(context.device, &poolInfo, nullptr, &commandPool_);
        if (result != VK_SUCCESS)
        {
            report(result, "vkCreateCommandPool for presentation", error);
            shutdown();
            return false;
        }

        std::array<VkCommandBuffer, std::tuple_size_v<decltype(frames_)>> commands{};
        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = commandPool_;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = static_cast<uint32_t>(commands.size());
        result = vkAllocateCommandBuffers(context.device, &allocateInfo, commands.data());
        if (result != VK_SUCCESS)
        {
            report(result, "vkAllocateCommandBuffers for presentation", error);
            shutdown();
            return false;
        }

        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (std::size_t i = 0; i < frames_.size(); ++i)
        {
            auto &frame = frames_[i];
            frame.commands = commands[i];
            result = vkCreateSemaphore(context.device, &semaphoreInfo, nullptr, &frame.acquired);
            if (result != VK_SUCCESS)
            {
                report(result, "vkCreateSemaphore for image acquisition", error);
                shutdown();
                return false;
            }
            result = vkCreateFence(context.device, &fenceInfo, nullptr, &frame.submitted);
            if (result != VK_SUCCESS)
            {
                report(result, "vkCreateFence for presentation commands", error);
                shutdown();
                return false;
            }
        }
        const char *trace = std::getenv("SOTC_VULKAN_PRESENT_STAGES");
        if (trace && trace[0] == '1' && trace[1] == '\0')
        {
            try
            {
                stages_.reserve(131072);
                std::fputs("[vulkan] presentation stages trace enabled\n", stderr);
            }
            catch (const std::bad_alloc &)
            {
                std::fputs("[vulkan] could not allocate presentation stages trace\n", stderr);
            }
        }
        return true;
    }

    bool Presenter::enableDesktopPacing(PresentCallback callback, std::string &error)
    {
        if (!context_ || pacing_ || !callback)
        {
            error = "Vulkan desktop pacing requires an initialized presenter and a completion callback";
            return false;
        }
        try
        {
            const char *option = std::getenv("SOTC_VULKAN_PACING_RECOVER");
            const bool recover = option && option[0] == '1' && option[1] == '\0';
            pacing_ = std::make_unique<Pacing>(*this, std::move(callback), recover);
            if (recover)
                std::fputs("[vulkan] immediate pacing recovery enabled\n", stderr);
        }
        catch (const std::system_error &failure)
        {
            error = std::string("Creating the Vulkan presentation thread: ") + failure.what();
            return false;
        }
        return true;
    }

    void Presenter::flushPresentations() const
    {
        if (pacing_)
            pacing_->drain();
    }

    VkResult Presenter::waitIdle() const
    {
        if (!context_)
            return VK_SUCCESS;
        flushPresentations();
        return pacing_ ? context_->waitIdle() : vkDeviceWaitIdle(context_->device);
    }

    void Presenter::destroySwapchain()
    {
        for (const auto &image : images_)
            if (image.ready)
                vkDestroySemaphore(context_->device, image.ready, nullptr);
        images_.clear();
        if (swapchain_)
            vkDestroySwapchainKHR(context_->device, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
        extent_ = {};
        format_ = VK_FORMAT_UNDEFINED;
        rebuildNeeded_ = true;
    }

    void Presenter::shutdown()
    {
        if (!context_)
            return;
        waitIdle();
        pacing_.reset();
        writeStages();
        std::vector<PresentStages>().swap(stages_);
        destroySwapchain();
        for (auto &frame : frames_)
        {
            if (frame.submitted)
                vkDestroyFence(context_->device, frame.submitted, nullptr);
            if (frame.acquired)
                vkDestroySemaphore(context_->device, frame.acquired, nullptr);
            frame = {};
        }
        if (commandPool_)
            vkDestroyCommandPool(context_->device, commandPool_, nullptr);
        commandPool_ = VK_NULL_HANDLE;
        context_ = nullptr;
        nextFrame_ = 0;
        suboptimal_ = false;
        terminalResult_ = VK_SUCCESS;
    }

    void Presenter::setVsync(bool enabled)
    {
        if (vsync_ != enabled)
        {
            if (pacing_)
            {
                pacing_->drain();
                pacing_->reset();
            }
            vsync_ = enabled;
            rebuildNeeded_ = true;
        }
    }

    VkResult Presenter::rebuild(VkExtent2D framebufferExtent, VkFormat sourceFormat, std::string &error)
    {
        VkSurfaceCapabilitiesKHR capabilities{};
        VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(context_->physicalDevice, context_->surface, &capabilities);
        if (result != VK_SUCCESS)
            return report(result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", error);
        if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        {
            error = "The Vulkan surface does not support transfer destinations";
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        }

        VkExtent2D extent = capabilities.currentExtent;
        if (extent.width == UINT32_MAX)
        {
            extent.width = std::clamp(framebufferExtent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
            extent.height = std::clamp(framebufferExtent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
        }
        if (!validImageExtent(extent))
            return VK_NOT_READY;

        VkFormat format = VK_FORMAT_UNDEFINED;
        bool canBlit = false;
        VkFilter filter = VK_FILTER_NEAREST;
        result = chooseFormat(*context_, sourceFormat, format, canBlit, filter);
        if (result != VK_SUCCESS)
            return report(result, "Choosing an SDR Vulkan swapchain format", error);

        VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
        result = choosePresentMode(*context_, vsync_, presentMode);
        if (result != VK_SUCCESS)
            return report(result, "Choosing a Vulkan present mode", error);

        if (swapchain_)
        {
            result = waitIdle();
            if (result != VK_SUCCESS)
                return report(result, "vkDeviceWaitIdle before replacing the swapchain", error);
            destroySwapchain();
        }

        uint32_t imageCount = capabilities.minImageCount;
        if (!capabilities.maxImageCount || imageCount < capabilities.maxImageCount)
            ++imageCount;
        const uint32_t queues[] = {context_->graphicsQueueFamily, context_->presentQueueFamily};

        VkSwapchainCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        info.surface = context_->surface;
        info.minImageCount = imageCount;
        info.imageFormat = format;
        info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (queues[0] != queues[1])
        {
            info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = 2;
            info.pQueueFamilyIndices = queues;
        }
        info.preTransform = (capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : capabilities.currentTransform;
        info.compositeAlpha = chooseCompositeAlpha(capabilities.supportedCompositeAlpha);
        info.presentMode = presentMode;
        info.clipped = VK_TRUE;
        result = vkCreateSwapchainKHR(context_->device, &info, nullptr, &swapchain_);
        if (result != VK_SUCCESS)
            return report(result, "vkCreateSwapchainKHR", error);

        std::vector<VkImage> swapchainImages;
        do
        {
            uint32_t count = 0;
            result = vkGetSwapchainImagesKHR(context_->device, swapchain_, &count, nullptr);
            if (result != VK_SUCCESS)
                break;
            swapchainImages.resize(count);
            result = vkGetSwapchainImagesKHR(context_->device, swapchain_, &count, swapchainImages.data());
            swapchainImages.resize(count);
        } while (result == VK_INCOMPLETE);
        if (result != VK_SUCCESS || swapchainImages.empty())
        {
            destroySwapchain();
            return report(result == VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : result, "vkGetSwapchainImagesKHR", error);
        }

        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        images_.resize(swapchainImages.size());
        for (std::size_t i = 0; i < images_.size(); ++i)
        {
            images_[i].image = swapchainImages[i];
            result = vkCreateSemaphore(context_->device, &semaphoreInfo, nullptr, &images_[i].ready);
            if (result != VK_SUCCESS)
            {
                destroySwapchain();
                return report(result, "vkCreateSemaphore for swapchain image", error);
            }
        }

        extent_ = extent;
        framebufferExtent_ = framebufferExtent;
        format_ = format;
        sourceFormat_ = sourceFormat;
        presentMode_ = presentMode;
        canBlit_ = canBlit;
        blitFilter_ = filter;
        rebuildNeeded_ = false;
        return VK_SUCCESS;
    }

    PresentResult Presenter::present(const PresentImage &source, VkExtent2D framebufferExtent, std::string &error)
    {
        const bool trace = stages_.size() < stages_.capacity();
        const auto begin = trace ? PresentPacer::Clock::now() : PresentPacer::TimePoint{};
        flushPresentations();
        // Drain completes the previous sample. Only send() finishes a queued
        // sample, even if it runs before enqueue returns.
        PresentStages *stages = nullptr;
        if (trace)
        {
            stages = &stages_.emplace_back();
            stages->frameId = source.frameId;
            stages->begin = begin;
            stages->drainEnd = PresentPacer::Clock::now();
        }
        const auto result = prepareAndPresent(source, framebufferExtent, error, stages);
        if (stages && result != PresentResult::Queued)
            stages->result = result;
        return result;
    }

    PresentResult Presenter::prepareAndPresent(const PresentImage &source, VkExtent2D framebufferExtent,
                                               std::string &error, PresentStages *stages)
    {
        error.clear();
        if (!context_)
        {
            error = "The Vulkan presenter is uninitialized";
            return PresentResult::Failed;
        }
        if (terminalResult_ != VK_SUCCESS)
        {
            report(terminalResult_, "The Vulkan presenter", error);
            return presentFailure(terminalResult_);
        }
        if (framebufferExtent.width == 0 || framebufferExtent.height == 0)
            return PresentResult::Deferred;

        if (!source.image || !validImageExtent(source.extent) || !source.stage ||
            source.layout == VK_IMAGE_LAYOUT_UNDEFINED || source.layout == VK_IMAGE_LAYOUT_PREINITIALIZED ||
            std::find(std::begin(kDisplayFormats), std::end(kDisplayFormats), source.format) == std::end(kDisplayFormats))
        {
            error = "Invalid Vulkan presentation source image";
            return PresentResult::Failed;
        }

        VkResult result;
        if (rebuildNeeded_ || !sameExtent(framebufferExtent, framebufferExtent_) || source.format != sourceFormat_)
        {
            result = rebuild(framebufferExtent, source.format, error);
            if (result != VK_SUCCESS)
                return presentFailure(result);
        }

        VkRect2D destination = source.destination;
        if (destination.extent.width == 0 && destination.extent.height == 0)
        {
            destination = {{0, 0}, extent_};
            const double aspect = source.aspectRatio;
            if (std::isfinite(aspect) && aspect > 0.0)
            {
                const double width = extent_.width, height = extent_.height;
                destination.extent.width = static_cast<uint32_t>(std::max(1.0, std::min(width, height * aspect)));
                destination.extent.height = static_cast<uint32_t>(std::max(1.0, std::min(height, width / aspect)));
                destination.offset.x = static_cast<int32_t>((extent_.width - destination.extent.width) / 2);
                destination.offset.y = static_cast<int32_t>((extent_.height - destination.extent.height) / 2);
            }
        }
        if (!validImageExtent(destination.extent) || destination.offset.x < 0 || destination.offset.y < 0 ||
            static_cast<uint64_t>(destination.offset.x) + destination.extent.width > extent_.width ||
            static_cast<uint64_t>(destination.offset.y) + destination.extent.height > extent_.height)
        {
            error = "The destination rectangle is outside the Vulkan swapchain image";
            return PresentResult::Failed;
        }
        const bool copy = source.format == format_ && sameExtent(source.extent, destination.extent);
        if (!copy && !canBlit_)
        {
            error = "The Vulkan device cannot blit between the source and swapchain images";
            return PresentResult::Failed;
        }

        Frame &frame = frames_[nextFrame_];
        if (stages)
            stages->fenceBegin = PresentPacer::Clock::now();
        result = vkWaitForFences(context_->device, 1, &frame.submitted, VK_TRUE, UINT64_MAX);
        if (stages)
            stages->fenceEnd = PresentPacer::Clock::now();
        if (result != VK_SUCCESS)
            return presentFailure(report(result, "vkWaitForFences for presentation commands", error));
        result = vkResetCommandBuffer(frame.commands, 0);
        if (result != VK_SUCCESS)
            return presentFailure(report(result, "vkResetCommandBuffer for presentation", error));

        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        result = vkBeginCommandBuffer(frame.commands, &beginInfo);
        if (result != VK_SUCCESS)
            return presentFailure(report(result, "vkBeginCommandBuffer for presentation", error));

        uint32_t index = 0;
        if (stages)
            stages->acquireBegin = PresentPacer::Clock::now();
        result = vkAcquireNextImageKHR(context_->device, swapchain_, kAcquireTimeoutNs, frame.acquired, VK_NULL_HANDLE, &index);
        if (stages)
        {
            stages->acquireEnd = PresentPacer::Clock::now();
            stages->acquireResult = result;
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR)
        {
            rebuildNeeded_ = true;
            suboptimal_ = false;
            return PresentResult::Deferred;
        }
        if (result == VK_TIMEOUT || result == VK_NOT_READY)
            return PresentResult::Deferred;
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
            return presentFailure(report(result, "vkAcquireNextImageKHR", error));
        const bool acquiredSuboptimal = result == VK_SUBOPTIMAL_KHR;

        const auto &image = images_[index];
        recordTransfer(frame.commands, source, image.image, extent_, destination, copy, blitFilter_);
        result = vkEndCommandBuffer(frame.commands);
        if (stages)
            stages->recordEnd = PresentPacer::Clock::now();
        if (result != VK_SUCCESS)
        {
            terminalResult_ = result;
            return presentFailure(report(result, "vkEndCommandBuffer for presentation", error));
        }
        result = vkResetFences(context_->device, 1, &frame.submitted);
        if (result != VK_SUCCESS)
        {
            terminalResult_ = result;
            return presentFailure(report(result, "vkResetFences for presentation commands", error));
        }

        constexpr VkPipelineStageFlags acquireStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.acquired;
        submit.pWaitDstStageMask = &acquireStage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &frame.commands;
        // Reacquisition of this image orders reuse of its presentation semaphore.
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &image.ready;
        {
            std::unique_lock queueLock(context_->queueMutex, std::defer_lock);
            if (stages && pacing_)
                stages->submitLock = PresentPacer::Clock::now();
            if (pacing_)
                queueLock.lock();
            if (stages)
            {
                stages->submitBegin = PresentPacer::Clock::now();
                if (!pacing_)
                    stages->submitLock = stages->submitBegin;
            }
            result = vkQueueSubmit(context_->graphicsQueue, 1, &submit, frame.submitted);
            if (stages)
                stages->submitEnd = PresentPacer::Clock::now();
        }
        if (result != VK_SUCCESS)
        {
            terminalResult_ = result;
            return presentFailure(report(result, "vkQueueSubmit for presentation", error));
        }
        nextFrame_ = (nextFrame_ + 1) % frames_.size();

        const PreparedPresent prepared{swapchain_, image.ready, index, acquiredSuboptimal, stages};
        if (pacing_ && !vsync_ && presentMode_ == VK_PRESENT_MODE_IMMEDIATE_KHR)
        {
            pacing_->enqueue(prepared);
            return PresentResult::Queued;
        }
        return presentPrepared(prepared, &error);
    }

    PresentResult Presenter::presentPrepared(const PreparedPresent &frame, std::string *error, PresentTiming *timing)
    {
        VkPresentInfoKHR presentInfo{};
        presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &frame.ready;
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &frame.swapchain;
        presentInfo.pImageIndices = &frame.index;
        VkResult result;
        {
            std::unique_lock queueLock(context_->queueMutex, std::defer_lock);
            if (frame.stages && pacing_)
                frame.stages->presentLock = PresentPacer::Clock::now();
            if (pacing_)
                queueLock.lock();
            const bool trace = timing || frame.stages;
            const auto begin = trace ? PresentPacer::Clock::now() : PresentPacer::TimePoint{};
            result = vkQueuePresentKHR(context_->presentQueue, &presentInfo);
            if (trace)
            {
                const auto end = PresentPacer::Clock::now();
                if (timing)
                {
                    timing->driverBegin = begin;
                    timing->driverEnd = end;
                }
                if (frame.stages)
                {
                    if (!pacing_)
                        frame.stages->presentLock = begin;
                    frame.stages->driverBegin = begin;
                    frame.stages->driverEnd = end;
                    frame.stages->presentResult = result;
                }
            }
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR)
        {
            rebuildNeeded_ = true;
            suboptimal_ = false;
            return PresentResult::Deferred;
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        {
            terminalResult_ = result;
            if (error)
                report(result, "vkQueuePresentKHR", *error);
            else
                std::fprintf(stderr, "[vulkan] vkQueuePresentKHR: %d\n", static_cast<int>(result));
            return presentFailure(result);
        }

        // Some surfaces can keep reporting suboptimal after a successful
        // rebuild. Recreate only once per run of that status.
        const bool nowSuboptimal = frame.acquiredSuboptimal || result == VK_SUBOPTIMAL_KHR;
        rebuildNeeded_ = nowSuboptimal && !suboptimal_;
        suboptimal_ = nowSuboptimal;
        return PresentResult::Presented;
    }
}
