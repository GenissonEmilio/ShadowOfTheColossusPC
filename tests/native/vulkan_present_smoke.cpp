// Exercise geometry and WSI on one device without creating an OpenGL context.
#include "vulkan/vk_backend.h"
#include "vulkan/vk_presenter.h"
#include "vulkan/vk_surface_desktop.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <cstdio>
#include <string_view>

namespace
{
using namespace native_renderer;

struct GlfwSession
{
    ~GlfwSession() { glfwTerminate(); }
};

struct PresentationState
{
    unsigned presented = 0;
    unsigned accepted = 0;
    unsigned paced = 0;
    unsigned flushes = 0;
    bool vsync = true;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    std::string failure;
};

class SurfaceSink final : public vulkan::FrameSink
{
public:
    SurfaceSink(const vulkan::DesktopSurface &surface, PresentationState &state, bool pace)
        : surface_(surface), state_(state), pace_(pace) {}
    ~SurfaceSink() override { presenter_.shutdown(); }

    bool initialize(vulkan::Context &context, std::string &error) override
    {
        if (!presenter_.initialize(context, error))
            return false;
        if (!pace_)
            return true;
        return presenter_.enableDesktopPacing([this](vulkan::PresentResult result, VkPresentModeKHR mode) {
            if (result == vulkan::PresentResult::Presented)
            {
                ++state_.presented;
                ++state_.paced;
                state_.mode = mode;
            }
        }, error);
    }

    bool flushPresentations() override
    {
        presenter_.flushPresentations();
        ++state_.flushes;
        return state_.failure.empty();
    }

    bool present(const vulkan::GeometryFrame &frame, std::string &error) override
    {
        presenter_.setVsync(state_.vsync);
        vulkan::PresentImage image{frame.image, frame.format, frame.extent};
        if (!state_.vsync)
        {
            // The backend already did the transfer-source barrier before handing off the image.
            image.stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            image.access = VK_ACCESS_TRANSFER_READ_BIT;
        }
        const auto result = presenter_.present(image, surface_.framebufferExtent(), error);
        if (result == vulkan::PresentResult::Presented)
        {
            ++state_.accepted;
            ++state_.presented;
            state_.mode = presenter_.presentMode();
        }
        if (result == vulkan::PresentResult::Queued)
        {
            ++state_.accepted;
            return true;
        }
        if (result == vulkan::PresentResult::Presented || result == vulkan::PresentResult::Deferred)
            return true;
        state_.failure = error.empty() ? "Vulkan swapchain presentation failed" : error;
        return false;
    }

private:
    const vulkan::DesktopSurface &surface_;
    PresentationState &state_;
    bool pace_;
    vulkan::Presenter presenter_;
};

int skip(const std::string &error)
{
    std::fprintf(stderr, "SKIP: %s\n", error.c_str());
    return 77;
}

int fail(const std::string &error)
{
    std::fprintf(stderr, "FAIL: %s\n", error.c_str());
    return 1;
}
}

int main(int argc, char **argv)
{
    const bool pace = argc == 2 && std::string_view(argv[1]) == "--pace";
    if (!glfwInit())
        return skip("GLFW is unavailable");
    const GlfwSession glfw;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    vulkan::DesktopSurface surface;
    vulkan::ContextOptions options;
    std::string error;
    if (!surface.initialize(160, 120, "Shadow of the Colossus Vulkan test", error) ||
        !surface.contextOptions(options, error))
        return skip(error);

    PresentationState state;
    auto sink = std::make_unique<SurfaceSink>(surface, state, pace);
    std::unique_ptr<detail::Backend> backend(detail::createVulkanBackend(options, std::move(sink), error));
    if (!backend)
        return fail(error);

    constexpr Vertex vertices[] = {
        {-1, -1, 2, 0, 0, 1, 0, 1, 255, 0, 0, 128},
        { 1, -1, 2, 0, 0, 1, 1, 1, 0, 255, 0, 128},
        { 0,  1, 2, 0, 0, 1, 0.5f, 0, 0, 0, 255, 128},
    };
    constexpr float projection[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    constexpr uint32_t mesh = 1;
    backend->uploadMesh(mesh, vertices, 3, false);
    if (!backend->hasMesh(mesh))
        return fail("Vulkan geometry upload failed");

    const auto presentFrames = [&](uint32_t width, uint32_t height)
    {
        const auto accepted = state.accepted;
        const auto presented = state.presented;
        for (unsigned attempt = 0; attempt < 8 && state.accepted - accepted < 3 && state.failure.empty(); ++attempt)
        {
            glfwPollEvents();
            backend->beginFrame();
            // Replace resources while the previous GPU submission can still
            // be using them. A resize also exercises presentation retirement.
            constexpr uint64_t texture = 2;
            const uint8_t texel[] = {128, static_cast<uint8_t>(128 + attempt), 128, 128};
            backend->uploadTexture(texture, 1, 1, texel, 1);
            backend->uploadMesh(mesh, vertices, 3, attempt % 2 == 0);
            DrawState draw;
            draw.texture = texture;
            backend->draw(mesh, projection, draw);
            backend->endFrame(width, height);
        }
        const auto flushes = state.flushes;
        backend->finishFrames();
        return state.flushes == flushes + 1 && state.presented - presented == 3;
    };
    if (!presentFrames(160, 120))
        return fail(state.failure.empty() ? "Vulkan swapchain did not present three frames" : state.failure);
    if (state.mode != VK_PRESENT_MODE_FIFO_KHR)
        return fail("VSync selected a non-FIFO present mode");
    state.vsync = false;
    if (!presentFrames(160, 120))
        return fail(state.failure.empty() ? "Vulkan swapchain failed after disabling VSync" : state.failure);
    if (state.mode != VK_PRESENT_MODE_IMMEDIATE_KHR && state.mode != VK_PRESENT_MODE_MAILBOX_KHR &&
        state.mode != VK_PRESENT_MODE_FIFO_KHR)
        return fail("Unexpected Vulkan present mode for VSync off");
    if (pace && state.mode == VK_PRESENT_MODE_IMMEDIATE_KHR && state.paced != 3)
        return fail("Vulkan lost a paced presentation or completed it on the synchronous path");
    state.vsync = true;
    glfwSetWindowSize(surface.window(), 200, 144);
    glfwPollEvents();
    const auto extent = surface.framebufferExtent();
    if (!extent.width || !extent.height)
        return fail("Vulkan window lost its framebuffer after resize");
    if (!presentFrames(extent.width, extent.height))
        return fail(state.failure.empty() ? "Vulkan swapchain did not present three frames after resize" : state.failure);
    if (state.mode != VK_PRESENT_MODE_FIFO_KHR)
        return fail("Vulkan swapchain did not restore VSync after resize");

    const auto primary = glfwGetPrimaryMonitor();
    const GLFWvidmode *mode = primary ? glfwGetVideoMode(primary) : nullptr;
    if (mode && vulkan::DesktopSurface::supportsWindowPlacement())
    {
        const GLFWvidmode expectedMode = *mode;
        auto *window = surface.window();
        const auto waitForWindow = [](auto ready) {
            const double deadline = glfwGetTime() + 1.0;
            do
            {
                glfwPollEvents();
                if (ready())
                    return true;
                glfwWaitEventsTimeout(0.01);
            } while (glfwGetTime() < deadline);
            return false;
        };
        int x, y, restoredX, restoredY, restoredWidth, restoredHeight;
        glfwGetMonitorPos(primary, &x, &y);
        glfwSetWindowPos(window, x + 16, y + 24);
        waitForWindow([&] {
            glfwGetWindowPos(window, &restoredX, &restoredY);
            return restoredX == x + 16 && restoredY == y + 24;
        });
        glfwGetWindowPos(window, &restoredX, &restoredY);
        glfwGetWindowSize(window, &restoredWidth, &restoredHeight);

        surface.setFullscreen(true);
        int fullscreenWidth, fullscreenHeight, fullscreenX, fullscreenY;
        const bool coversMonitor = waitForWindow([&] {
            glfwGetWindowSize(window, &fullscreenWidth, &fullscreenHeight);
            glfwGetWindowPos(window, &fullscreenX, &fullscreenY);
            return fullscreenWidth == expectedMode.width && fullscreenHeight == expectedMode.height &&
                   fullscreenX == x && fullscreenY == y;
        });
        const auto fullscreenExtent = surface.framebufferExtent();
        const auto actualMode = glfwGetVideoMode(primary);
        if (!surface.fullscreen() || glfwGetWindowAttrib(window, GLFW_DECORATED) ||
            glfwGetWindowMonitor(window) || !coversMonitor ||
            !actualMode || actualMode->width != expectedMode.width || actualMode->height != expectedMode.height ||
            actualMode->refreshRate != expectedMode.refreshRate || !fullscreenExtent.width || !fullscreenExtent.height)
        {
            std::fprintf(stderr, "Fullscreen %dx%d at %d,%d (decorated=%d), expected %dx%d at %d,%d\n",
                         fullscreenWidth, fullscreenHeight, fullscreenX, fullscreenY,
                         glfwGetWindowAttrib(window, GLFW_DECORATED), expectedMode.width, expectedMode.height, x, y);
            return fail("Vulkan fullscreen did not cover the monitor in its current display mode");
        }
        if (!presentFrames(fullscreenExtent.width, fullscreenExtent.height))
            return fail(state.failure.empty() ? "Vulkan swapchain failed in fullscreen" : state.failure);

        surface.setFullscreen(true);
        surface.setFullscreen(false);
        int width, height;
        const bool restored = waitForWindow([&] {
            glfwGetWindowPos(window, &x, &y);
            glfwGetWindowSize(window, &width, &height);
            return x == restoredX && y == restoredY && width == restoredWidth && height == restoredHeight;
        });
        if (surface.fullscreen() || !glfwGetWindowAttrib(window, GLFW_DECORATED) || !restored)
        {
            std::fprintf(stderr, "Restored %dx%d at %d,%d (decorated=%d), expected %dx%d at %d,%d\n",
                         width, height, x, y, glfwGetWindowAttrib(window, GLFW_DECORATED),
                         restoredWidth, restoredHeight, restoredX, restoredY);
            return fail("Vulkan fullscreen did not restore the window's geometry and decorations");
        }
        if (!presentFrames(extent.width, extent.height))
            return fail(state.failure.empty() ? "Vulkan swapchain failed after leaving fullscreen" : state.failure);
    }

    std::printf("Vulkan swapchain presented %u frames (%u paced) through VSync changes and window transitions\n",
                state.presented, state.paced);
}
