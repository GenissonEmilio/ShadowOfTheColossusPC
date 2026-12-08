// ROM-free Vulkan regression. Runs offscreen without any renderer globals.
#include "vulkan/vk_screen_color.h"
#include "vulkan/vk_temporal_history.h"

#include <cstdio>
#include <cstdlib>

namespace
{
    using namespace native_renderer;
    using namespace native_renderer::vulkan;

    void require(bool ok, const char *message, const std::string &error = {})
    {
        if (ok)
            return;
        std::fprintf(stderr, "FAIL: %s\n%s\n", message, error.c_str());
        std::exit(1);
    }

    void checkPlan()
    {
        DrawState haze, water, mirror;
        haze.screenCopy = true;
        water.refractionSample = true;
        water.order = 13; // The water source still captures before layer 9.
        mirror.reflectionSource = true;

        ScreenCopyPlan plan(false, 2.0f, 1.0f, 2.0f);
        haze.order = 23;
        plan.add(haze);
        haze.order = 19;
        plan.add(haze);
        plan.add(haze);
        plan.add(water);
        haze.order = 9;
        plan.add(haze);
        plan.add(mirror);
        const auto &copies = plan.captures();
        require(plan.waterSource() == ScreenSource::Reduced && plan.hazeSource() == ScreenSource::Full,
                "cold feedback falls back to a reduced copy, and full copies are selectable");
        require(copies.size() == 3 && copies[0].order == 9 && copies[0].water && copies[0].haze &&
                copies[1].order == 19 && copies[1].haze && !copies[1].water &&
                copies[2].order == 23 && copies[2].haze && !copies[2].water,
                "unordered submissions merge same-layer captures and preserve every layer boundary");
        require(!plan.hasReflection(), "reflection sources alone do not need a reflection pass");
        DrawState reflection;
        reflection.reflectionSample = true;
        plan.add(reflection);
        require(plan.hasReflection() && plan.reflectionSize() == 1024, "reflection requests use the configured detail");

        ScreenCopyPlan feedback(true, 2.0f, 2.0f, 0.0f);
        feedback.add(haze);
        feedback.add(water);
        require(feedback.waterSource() == ScreenSource::Previous && feedback.hazeSource() == ScreenSource::Previous &&
                feedback.captures().empty(), "ready feedback needs no current-frame capture");

        plan.reset(true, 2.0f, 2.0f, 0.0f);
        plan.add(reflection);
        require(plan.captures().empty() && !plan.hasReflection() && plan.reflectionSize() == 256,
                "new frame forgets captures and reflection sources");
    }

    struct Commands
    {
        explicit Commands(const Context &ctx) : context(ctx)
        {
            VkCommandPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            poolInfo.queueFamilyIndex = ctx.graphicsQueueFamily;
            require(vkCreateCommandPool(ctx.device, &poolInfo, nullptr, &pool) == VK_SUCCESS, "create fixture command pool");
            VkCommandBufferAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocation.commandPool = pool;
            allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocation.commandBufferCount = 1;
            require(vkAllocateCommandBuffers(ctx.device, &allocation, &cmd) == VK_SUCCESS, "allocate fixture command buffer");
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            require(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS, "begin fixture commands");
        }

        ~Commands() { vkDestroyCommandPool(context.device, pool, nullptr); }

        void submit() const
        {
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            require(vkEndCommandBuffer(cmd) == VK_SUCCESS, "end fixture commands");
            require(vkQueueSubmit(context.graphicsQueue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS &&
                    vkQueueWaitIdle(context.graphicsQueue) == VK_SUCCESS, "finish fixture commands");
        }

        const Context &context;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
    };

    void writeHistory(const Context &context, TemporalHistory &history, VkExtent2D extent,
                      const std::vector<uint8_t> &topDown, bool captureScreen)
    {
        HostBuffer staging(context);
        require(staging.create(topDown.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT) == VK_SUCCESS, "allocate scene pixels");
        std::memcpy(staging.data, topDown.data(), topDown.size());
        staging.dirty = true;
        require(staging.flush() == VK_SUCCESS, "flush scene pixels");
        ColorImage scene(context, extent);
        require(scene.create() == VK_SUCCESS, "create scene color image");
        require(history.preparePrevious(extent) == VK_SUCCESS, "allocate previous frame");

        ScreenCopyPlan plan(false, 0.0f, 1.0f, 1.0f);
        if (captureScreen)
        {
            DrawState effect;
            effect.order = 19;
            effect.screenCopy = effect.refractionSample = true;
            plan.add(effect);
        }
        ScreenColor screen(context);
        require(screen.prepare(extent, plan) == VK_SUCCESS, "allocate both screen color sources");
        if (captureScreen)
            require(screen.hazeView() && screen.waterView() && screen.hazeView() != screen.waterView(),
                    "water and haze maintain independent captures");

        Commands commands(context);
        discardColorForCopy(commands.cmd, scene.image);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyBufferToImage(commands.cmd, staging.buffer, scene.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        transitionColor(commands.cmd, scene.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        for (const auto &capture : plan.captures())
            screen.recordCapture(commands.cmd, scene.image, extent, capture);
        history.recordPrevious(commands.cmd, scene.image, extent);
        commands.submit();
        history.commitPrevious();
    }
}

int main()
{
    checkPlan();
    std::string error;
    Context context;
    if (!context.initialize({}, error))
    {
        std::fprintf(stderr, "SKIP: Vulkan device unavailable (%s)\n", error.c_str());
        return 77;
    }

    TemporalHistory history(context);
    std::vector<uint8_t> blob;
    require(!history.capture(blob, error), "capture requires successful GPU history");

    const VkExtent2D extent{2, 2};
    const std::vector<uint8_t> topDown = {255, 0, 0, 128, 0, 255, 0, 120, 0, 0, 255, 100, 255, 255, 0, 80};
    const std::vector<uint8_t> bottomUp = {0, 0, 255, 100, 255, 255, 0, 80, 255, 0, 0, 128, 0, 255, 0, 120};
    writeHistory(context, history, extent, topDown, true);
    require(history.previousView(extent) != VK_NULL_HANDLE, "completed frame is available for feedback");
    require(history.capture(blob, error), "capture GPU history", error);
    detail::HistoryState state;
    require(detail::decodeHistoryState(blob, state, error) && state.previous == bottomUp,
            "saved GPU pixels match GL bottom-up row and alpha layout", error);

    const VkExtent2D nextExtent{3, 2};
    require(history.preparePrevious(nextExtent) == VK_SUCCESS, "prepare a different render size");
    require(!history.previousView(nextExtent) && history.previousView(extent),
            "an unsubmitted resize keeps the prior history and does not expose an uninitialized image");
    std::vector<uint8_t> retained;
    require(history.capture(retained, error) && retained == blob, "unsubmitted frames preserve the prior snapshot", error);

    state.bloom = state.gsBloom = true;
    state.bloomPixels = {31, 19, 41, 128};
    state.gsBloomPixels.resize(64u * 64u * 4u);
    for (size_t i = 0; i < state.gsBloomPixels.size(); ++i)
        state.gsBloomPixels[i] = static_cast<uint8_t>((i + i / 389u) % 256u);
    ps2state::Writer writer(blob, error, detail::HistoryStateLimit);
    require(detail::historyStateCodec(writer, state), "create a GL-compatible snapshot with every history plane", error);
    require(history.validate(blob, error) && history.restore(blob, error), "restore GL-compatible history", error);
    require(history.capture(retained, error) && retained == blob, "every restored RGBA8 history plane round-trips exactly", error);

    auto invalid = blob;
    invalid.pop_back();
    require(!history.validate(invalid, error) && !history.restore(invalid, error), "reject truncated snapshots before replacing GPU images");
    require(history.capture(retained, error) && retained == blob, "failed restore retains valid history", error);

    writeHistory(context, history, nextExtent, std::vector<uint8_t>(nextExtent.width * nextExtent.height * 4u, 77), false);
    require(!history.previousView(extent) && history.previousView(nextExtent), "completed resize replaces previous feedback");
    require(history.capture(retained, error) && detail::decodeHistoryState(retained, state, error) &&
            state.width == 3 && state.height == 2 && state.previous == std::vector<uint8_t>(24, 77) &&
            !state.bloom && !state.gsBloom, "new frame records its own pixels and invalidates stale bloom histories", error);

    std::printf("PASS: Vulkan screen capture planning and temporal state\n");
}
