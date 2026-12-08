#include "vulkan/vk_backend.h"
#include "vulkan/vk_presenter.h"
#include "vulkan/vk_surface_android.h"

#include <android/log.h>
#include <android_native_app_glue.h>

#include <chrono>
#include <memory>
#include <string>

namespace
{
using namespace native_renderer;
constexpr char logTag[] = "SotcVulkanWsi";
constexpr unsigned frameGoal = 3;

struct Presentation
{
    unsigned presented = 0;
    std::string failure;
    std::string device;
};

class SurfaceSink final : public vulkan::FrameSink
{
public:
    SurfaceSink(const vulkan::AndroidSurface &surface, Presentation &state)
        : m_surface(surface), m_state(state) {}

    bool initialize(vulkan::Context &context, std::string &error) override
    {
        m_state.device = context.deviceDescription();
        return m_presenter.initialize(context, error);
    }

    bool present(const vulkan::GeometryFrame &frame, std::string &error) override
    {
        const auto result = m_presenter.present({frame.image, frame.format, frame.extent},
                                                 m_surface.extent(), error);
        if (result == vulkan::PresentResult::Deferred)
            return true;
        if (result != vulkan::PresentResult::Presented)
        {
            m_state.failure = error.empty() ? "Vulkan swapchain presentation failed" : error;
            return false;
        }

        if (++m_state.presented == frameGoal && m_presenter.waitIdle() != VK_SUCCESS)
        {
            m_state.failure = "Vulkan presentation queue failed to become idle";
            return false;
        }
        return true;
    }

private:
    const vulkan::AndroidSurface &m_surface;
    Presentation &m_state;
    vulkan::Presenter m_presenter;
};

struct Session
{
    vulkan::AndroidSurface surface;
    Presentation presentation;
    std::unique_ptr<detail::Backend> backend;
};

void onAppCommand(android_app *app, int32_t command)
{
    auto &session = *static_cast<Session *>(app->userData);
    const auto release = [&] { session.backend.reset(); };
    switch (command)
    {
    case APP_CMD_INIT_WINDOW:
        session.surface.setWindow(app->window, release);
        break;
    case APP_CMD_TERM_WINDOW:
    case APP_CMD_DESTROY:
        session.surface.setWindow(nullptr, release);
        break;
    case APP_CMD_RESUME:
        session.surface.setResumed(true, release);
        break;
    case APP_CMD_PAUSE:
    case APP_CMD_STOP:
        session.surface.setResumed(false, release);
        break;
    }
}

bool initializeBackend(Session &session)
{
    constexpr Vertex triangle[] = {
        {-1, -1, 2, 0, 0, 1, 0, 1, 255, 0, 0, 128},
        { 1, -1, 2, 0, 0, 1, 1, 1, 0, 255, 0, 128},
        { 0,  1, 2, 0, 0, 1, 0.5f, 0, 0, 0, 255, 128},
    };

    vulkan::ContextOptions options;
    options.instanceExtensions.push_back(vulkan::AndroidSurface::instanceExtension());
    options.createSurface = [window = session.surface.presentableWindow()](VkInstance instance, VkSurfaceKHR *surface)
    {
        return vulkan::AndroidSurface::create(instance, window, surface);
    };
    auto sink = std::make_unique<SurfaceSink>(session.surface, session.presentation);
    session.backend.reset(detail::createVulkanBackend(options, std::move(sink), session.presentation.failure));
    if (!session.backend)
        return false;

    session.backend->uploadMesh(1, triangle, 3, false);
    if (session.backend->hasMesh(1))
        return true;
    session.presentation.failure = "Vulkan geometry upload failed";
    return false;
}
}

void android_main(android_app *app)
{
    using Clock = std::chrono::steady_clock;
    constexpr float projection[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    Session session;
    app->userData = &session;
    app->onAppCmd = onAppCommand;

    const auto deadline = Clock::now() + std::chrono::seconds(15);
    bool finished = false;
    while (!app->destroyRequested)
    {
        int waitMs = finished ? -1 : 16;
        android_poll_source *source = nullptr;
        while (ALooper_pollOnce(waitMs, nullptr, nullptr, reinterpret_cast<void **>(&source)) >= 0)
        {
            if (source)
                source->process(app, source);
            if (app->destroyRequested)
                break;
            waitMs = 0;
            source = nullptr;
        }
        if (finished || app->destroyRequested)
            continue;

        const auto extent = session.surface.extent();
        if (Clock::now() >= deadline)
            session.presentation.failure = "Timed out before three real swapchain presentations";
        else if (extent.width && extent.height && (session.backend || initializeBackend(session)))
        {
            session.backend->beginFrame();
            session.backend->draw(1, projection, {});
            session.backend->endFrame(160, 120);
            session.backend->finishFrames();
        }

        const auto &state = session.presentation;
        if (!state.failure.empty())
        {
            __android_log_print(ANDROID_LOG_ERROR, logTag, "SOTC_ANDROID_VULKAN_WSI_FAIL %s",
                                state.failure.c_str());
            finished = true;
        }
        else if (state.presented == frameGoal)
        {
            __android_log_print(ANDROID_LOG_INFO, logTag, "SOTC_ANDROID_VULKAN_WSI_PASS frames=%u device=%s",
                                state.presented, state.device.c_str());
            finished = true;
        }

        if (finished)
        {
            session.backend.reset();
            ANativeActivity_finish(app->activity);
        }
    }
    app->onAppCmd = nullptr;
    app->userData = nullptr;
}
