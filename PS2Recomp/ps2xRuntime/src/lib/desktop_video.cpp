#include "desktop_widescreen.h"
#ifdef PS2X_DESKTOP_VIDEO
#include "desktop_antialias.h"
#include "desktop_fsr.h"
#include "desktop_frame_pacing.h"
#include "desktop_interpolation.h"
#include "gl_timer_pool.h"
#include "runtime/ps2_stats.h"
#include "presentation_shader_source.h"
#include "runtime/host_menu.h"
#include "rlgl.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#if defined(_WIN32) && !defined(__linux__) // Linux also tests the Windows fullscreen path with raylib stubs.
#include <atomic>
#include <cstdio>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define CloseWindow Win32CloseWindow
#define Rectangle Win32Rectangle
#define ShowCursor Win32ShowCursor
#include <windows.h>
#undef CloseWindow
#undef Rectangle
#undef ShowCursor
#undef DrawText
#undef LoadImage
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#endif
#if defined(__linux__) && !defined(__ANDROID__) && !defined(_WIN32) && __has_include("GLFW/glfw3.h")
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#endif
#if defined(__ANDROID__)
#include <EGL/egl.h>
#include "runtime/ps2_android_runtime.h"
#include "Kernel/Stubs/MPEG.h"
extern "C" unsigned int sotcAndroidSurfaceGeneration(void);
#endif

namespace desktop_video
{
namespace
{
    Shader loadPresentationShader(const char *fragment)
    {
#if defined(__ANDROID__)
        const std::string es = glesPresentationFragment(fragment);
        return LoadShaderFromMemory(kGlesPresentationVertex, es.c_str());
#else
        return LoadShaderFromMemory(nullptr, fragment);
#endif
    }
    Shader shader{};
    int sourceLocation = -1, outputLocation = -1, timeLocation = -1, fsrSharpenedLocation = -1;
    int windowWidth = 1024, windowHeight = 720;
    Vector2 windowPosition{};
    int windowResolution = 0;
    int restoreFrames = 0;
#if !defined(__ANDROID__)
    bool windowWasMaximized = false;
#endif
    int frameLimit = 0;
    int refreshRate = 60;
    double nextRefreshCheck = 0.0;
#if defined(__ANDROID__)
    EGLSurface swapSurface = EGL_NO_SURFACE;
    unsigned int swapSurfaceGeneration = 0;
    int swapInterval = -1;
#endif

    struct BuiltinShader
    {
        Shader shader{};
        int sourceSize = -1;
        int targetSize = -1;
        bool attempted = false;

        bool initialize(const char *fragment, const char *name, bool needsSourceSize, bool needsTargetSize = false)
        {
            if (!attempted)
            {
                attempted = true;
                Shader candidate = loadPresentationShader(fragment);
                if (candidate.id != rlGetShaderIdDefault())
                {
                    if (IsShaderValid(candidate))
                    {
                        if (needsSourceSize) sourceSize = GetShaderLocation(candidate, "sourceSize");
                        if (needsTargetSize) targetSize = GetShaderLocation(candidate, "targetSize");
                        if ((!needsSourceSize || sourceSize >= 0) && (!needsTargetSize || targetSize >= 0))
                            shader = candidate;
                    }
                    if (candidate.id && !shader.id) UnloadShader(candidate);
                }
                if (!shader.id) TraceLog(LOG_WARNING, "VIDEO: could not initialize %s", name);
            }
            return shader.id != 0;
        }

        void release()
        {
            if (shader.id) UnloadShader(shader);
            *this = {};
        }
    } easu, rcas, area, fxaaShader, motionShader, midpointShader;

    struct Pass
    {
        const BuiltinShader *program;
        int width, height;

        bool operator==(const Pass &) const = default;
    };

    struct FilterInput
    {
        PresentedFrame frame;
        unsigned int texture;
        int textureWidth, textureHeight;
        int sourceWidth, sourceHeight;
        int outputWidth, outputHeight;
        std::array<Pass, 3> passes;
        int offscreenPasses;
        bool integerMagnification;

        bool operator==(const FilterInput &) const = default;
    };

    struct FilterOutput
    {
        FilterInput input;
        Texture2D texture;
        Rectangle source;
        int fsrSharpened;
    };
    std::optional<FilterOutput> lastFilteredFrame;
    gl_profile::Pool<> presentationTimers{"host"};
    uintptr_t timerContext = 0;
    uint64_t timerFrame = 0;

    uintptr_t currentTimerContext()
    {
#if defined(__ANDROID__)
        return reinterpret_cast<uintptr_t>(eglGetCurrentContext());
#elif (defined(_WIN32) && !defined(__linux__)) || (defined(__linux__) && !defined(_WIN32) && __has_include("GLFW/glfw3.h"))
        return reinterpret_cast<uintptr_t>(glfwGetCurrentContext());
#else
        return 0;
#endif
    }

    void beginPresentationTimers(const PresentedFrame &frame, uint64_t hostFrameId)
    {
        if (!gl_profile::requested()) return;
        const uintptr_t context = currentTimerContext();
        if (context != timerContext)
        {
            // Do not delete query names belonging to a lost/replaced context.
            presentationTimers.abandon();
            timerContext = context;
        }
        if (!presentationTimers.attempted())
        {
            // Android's surface-generation counter is independent of the
            // EGL context: raylib rebinds its existing context to a new
            // surface. Query names survive that rebind.
            if (!context) presentationTimers.initialize({});
            else
            {
#if defined(__ANDROID__)
                presentationTimers.initialize(gl_profile::loadApi(eglGetProcAddress, true));
#elif (defined(_WIN32) && !defined(__linux__)) || (defined(__linux__) && !defined(_WIN32) && __has_include("GLFW/glfw3.h"))
                presentationTimers.initialize(gl_profile::loadApi(glfwGetProcAddress, false));
#else
                presentationTimers.initialize({});
#endif
            }
            std::fprintf(stderr, "[gl-timer] context=host status=%s\n", presentationTimers.available() ? "enabled" : "unsupported");
        }
        const char *source = frame.source == FrameSource::Native ? "native" :
            frame.source == FrameSource::Generated ? "generated" : frame.source == FrameSource::Gs ? "gs" : "blank";
        timerFrame = hostFrameId ? hostFrameId : timerFrame + 1;
        presentationTimers.beginFrame({timerFrame, ps2_stats::vblanks.load(std::memory_order_relaxed), frame.revision, source});
    }

    struct Target
    {
        RenderTexture2D frame{};
        int width = 0, height = 0;
        int filter = TEXTURE_FILTER_POINT;

        void release()
        {
            if (frame.texture.id) UnloadTexture(frame.texture);
            if (frame.id) rlUnloadFramebuffer(frame.id);
            *this = {};
        }

        bool prepare(int w, int h)
        {
            if (w == width && h == height) return frame.id != 0;
            // The presentation passes only need one RGBA8 attachment each.
            frame.id = rlLoadFramebuffer();
            if (frame.id)
            {
                constexpr int format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
                frame.texture = {rlLoadTexture(nullptr, w, h, format, 1), w, h, 1, format};
                rlFramebufferAttach(frame.id, frame.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
                if (!frame.texture.id || !rlFramebufferComplete(frame.id)) release();
            }
            // Remember a failed size until the layout changes.
            width = w;
            height = h;
            if (!frame.id)
                TraceLog(LOG_WARNING, "VIDEO: could not allocate presentation target (%dx%d)", w, h);
            return frame.id != 0;
        }

        void setFilter(int wanted)
        {
            if (wanted == filter) return;
            SetTextureFilter(frame.texture, wanted);
            filter = wanted;
        }
    };

    Target motionField, midpointFrame;

    std::array<Target, 3> targets;
    bool overTargetBudget = false;

    bool prepareTargets(const std::array<Pass, 3> &passes, int count)
    {
        // 96 MiB of optional color buffers, enough for two 4K buffers and
        // a typical resolve intermediate. Fall back to the original picture
        // for unusually large windows or insufficient GPU resources.
        constexpr long long maxTargetPixels = 96LL * 1024 * 1024 / 4;
        long long pixels = 0;
        for (int i = 0; i < count; ++i)
            pixels += static_cast<long long>(passes[i].width) * passes[i].height;
        const bool exceedsBudget = pixels > maxTargetPixels;
        if (exceedsBudget && !overTargetBudget)
            TraceLog(LOG_WARNING, "VIDEO: presentation targets exceed the 96 MiB budget");
        overTargetBudget = exceedsBudget;
        if (exceedsBudget) count = 0;
        for (int i = 0; i < static_cast<int>(targets.size()); ++i)
        {
            auto &target = targets[i];
            if (i < count && target.width == passes[i].width && target.height == passes[i].height) continue;
            const int oldWidth = target.width, oldHeight = target.height;
            const bool allocated = target.frame.id != 0;
            const double start = allocated ? GetTime() : 0.0;
            target.release();
            if (allocated)
                TraceLog(LOG_INFO, "VIDEO: presentation target %d released (%dx%d, %.2f ms)",
                         i, oldWidth, oldHeight, (GetTime() - start) * 1000.0);
        }
        if (exceedsBudget) return false;

        for (int i = 0; i < count; ++i)
        {
            auto &target = targets[i];
            const auto &pass = passes[i];
            const bool sizeChanged = target.width != pass.width || target.height != pass.height;
            const double start = sizeChanged ? GetTime() : 0.0;
            const bool prepared = target.prepare(pass.width, pass.height);
            if (sizeChanged)
                TraceLog(LOG_INFO, "VIDEO: presentation target %d allocation (%dx%d, %.2f ms, %s)",
                         i, pass.width, pass.height, (GetTime() - start) * 1000.0,
                         prepared ? "ready" : "failed");
            if (!prepared) return false;
        }
        return true;
    }

    void drawPass(const Pass &pass, Texture2D texture, Rectangle source, Rectangle destination)
    {
        const char *stage = pass.program == &easu ? "fsr_easu" : pass.program == &rcas ? "fsr_rcas" :
                            pass.program == &fxaaShader ? "fxaa" : "supersampling_resolve";
        // Raylib batches drawing. Flush any unrelated pending vertices before
        // the query, only when diagnosing. EndShaderMode flushes the pass.
        if (presentationTimers.available()) rlDrawRenderBatchActive();
        gl_profile::Scope profile(presentationTimers, stage);
        const int sourceSize[]{static_cast<int>(source.width), static_cast<int>(std::abs(source.height))};
        const int targetSize[]{pass.width, pass.height};
        const auto &program = *pass.program;
        if (program.sourceSize >= 0)
            SetShaderValue(program.shader, program.sourceSize, sourceSize, SHADER_UNIFORM_IVEC2);
        if (program.targetSize >= 0)
            SetShaderValue(program.shader, program.targetSize, targetSize, SHADER_UNIFORM_IVEC2);
        BeginShaderMode(program.shader);
        DrawTexturePro(texture, source, destination, {0, 0}, 0, WHITE);
        EndShaderMode();
    }

    bool fullscreenActive()
    {
#if defined(_WIN32)
        return IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
#elif defined(__linux__) && !defined(__ANDROID__)
        return IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) || IsWindowFullscreen();
#else
        return IsWindowFullscreen();
#endif
    }

#if !defined(__ANDROID__)
    bool compositorFullscreen()
    {
#if defined(__linux__) && !defined(_WIN32) && defined(GLFW_PLATFORM_WAYLAND)
        return glfwGetPlatform() == GLFW_PLATFORM_WAYLAND;
#else
        return false;
#endif
    }
#endif

#if defined(_WIN32) && !defined(__linux__)
    struct WindowTraceState
    {
        bool foreground, focused, visible, minimized, vsync;
        int targetFps;

        bool operator==(const WindowTraceState &) const = default;
    };
    std::optional<WindowTraceState> lastWindowTrace;
    std::atomic<bool> windowVsyncSynchronized{};
    OpenGlVsyncRecovery vsyncRecovery;

    bool traceWindowEnabled()
    {
        static const bool enabled = std::getenv("SOTC_PRESENT_STALL_TRACE") != nullptr;
        return enabled;
    }

    void traceWindowState(const char *phase, bool transition = false)
    {
        const auto window = static_cast<HWND>(GetWindowHandle());
        if (!window) return;
        const WindowTraceState state{GetForegroundWindow() == window, IsWindowFocused(), IsWindowVisible(window) != FALSE,
                                     IsIconic(window) != FALSE, IsWindowState(FLAG_VSYNC_HINT), frameLimit};
        if (!transition && lastWindowTrace == state) return;
        lastWindowTrace = state;

        MONITORINFOEXW monitor{};
        monitor.cbSize = sizeof(monitor);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        const bool modeKnown = GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
                               EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode);
        using WglGetSwapInterval = int (WINAPI *)();
        const auto swapInterval = glfwGetCurrentContext() && glfwExtensionSupported("WGL_EXT_swap_control")
            ? reinterpret_cast<WglGetSwapInterval>(glfwGetProcAddress("wglGetSwapIntervalEXT")) : nullptr;
        std::fprintf(stderr, "[present-window] t=%.3f phase=%s borderless=%d foreground=%d focused=%d visible=%d "
                             "minimized=%d window=%dx%d render=%dx%d monitorOrigin=%ld,%ld modeKnown=%d "
                             "mode=%lux%lu@%lu vsyncHint=%d wglInterval=%d targetFps=%d\n",
                     GetTime(), phase, fullscreenActive(), state.foreground, state.focused, state.visible,
                     state.minimized, GetScreenWidth(), GetScreenHeight(), GetRenderWidth(), GetRenderHeight(),
                     monitor.rcMonitor.left, monitor.rcMonitor.top, modeKnown, mode.dmPelsWidth, mode.dmPelsHeight,
                     mode.dmDisplayFrequency, state.vsync, swapInterval ? swapInterval() : -1, state.targetFps);
    }
#endif

}

#if defined(_WIN32) && !defined(__linux__)
bool focusedOpenGlVsync()
{
    return windowVsyncSynchronized.load(std::memory_order_relaxed);
}

bool watchOpenGlVsync()
{
    return vsyncRecovery.hardware() && IsWindowState(FLAG_VSYNC_HINT) &&
           IsWindowFocused() && !IsWindowResized();
}

void observeOpenGlVsyncDelay(uint64_t nowUs, uint64_t durationUs, uint64_t guestSubmissions)
{
    if (watchOpenGlVsync() && vsyncRecovery.observe(nowUs, durationUs, guestSubmissions))
        std::fprintf(stderr, "[present-sync] Windows OpenGL using software pacing after a %.2f ms "
                     "presentation stall with %llu guest submissions; toggle VSync to retry hardware sync\n",
                     durationUs / 1000.0, static_cast<unsigned long long>(guestSubmissions));
}

void observeOpenGlVsyncPicture(uint64_t nowUs, uint64_t durationUs, uint64_t swaps,
                              uint64_t guestSubmissions, uint64_t guestVblanks)
{
    if (watchOpenGlVsync() && vsyncRecovery.observePicture(nowUs, durationUs, swaps, guestSubmissions, guestVblanks))
        std::fprintf(stderr, "[present-sync] Windows OpenGL using software pacing after repeated or blocked pictures "
                     "(last gap %.2f ms, %llu swaps, %llu submissions); toggle VSync to retry hardware sync\n",
                     durationUs / 1000.0, static_cast<unsigned long long>(swaps),
                     static_cast<unsigned long long>(guestSubmissions));
}

void resetOpenGlVsyncPicture() { vsyncRecovery.resetPicture(); }
#endif

void updateWidescreenTarget(int drawableWidth, int drawableHeight)
{
    if (drawableWidth <= 0 || drawableHeight <= 0) return;
    constexpr float maxWideAspect = 32.f / 9.f;
    const float aspect = static_cast<float>(drawableWidth) / static_cast<float>(drawableHeight);
    desktop_video::widescreenTargetAspect.store(
        std::clamp(aspect, hostmenu::kOriginalAspect, maxWideAspect), std::memory_order_relaxed);
}

Rectangle destination(int width, int height, int sourceWidth, int sourceHeight, int mode)
{
    return destination(width, height, sourceWidth, sourceHeight, mode, hostmenu::kWidescreenAspect);
}

Rectangle destination(int width, int height, int sourceWidth, int sourceHeight, int mode,
                      float widescreenAspect)
{
    const float w = static_cast<float>(std::max(1, width));
    const float h = static_cast<float>(std::max(1, height));
    float dw = w, dh = h;
    if (mode == hostmenu::kScreenFit || mode == hostmenu::kScreenWidescreen)
    {
        float aspect = mode == hostmenu::kScreenWidescreen
            ? (widescreenAspect > 0.f ? widescreenAspect : hostmenu::kWidescreenAspect)
            : hostmenu::kOriginalAspect;
#if defined(__ANDROID__)
        const float adaptive = ps2x::android::activeWidescreenAspect();
        if (!ps2_stubs::mpegPlaybackActive() && adaptive > 0.0f)
            aspect = adaptive;
#endif
        dw = std::min(w, h * aspect);
        dh = std::min(h, w / aspect);
    }
    else if (mode == hostmenu::kScreenInteger)
    {
        const float sw = static_cast<float>(std::max(1, sourceWidth));
        const float sh = static_cast<float>(std::max(1, sourceHeight));
        const float scale = std::min(w / sw, h / sh);
        // Small windows must fit too, rather than cropping the source.
        const float whole = scale >= 1.0f ? std::floor(scale) : scale;
        dw = sw * whole; dh = sh * whole;
    }
    return {std::max(0.0f, (w - dw) * 0.5f), std::max(0.0f, (h - dh) * 0.5f), dw, dh};
}

void setWindowResolution(int resolution)
{
#if defined(__ANDROID__)
    (void)resolution; // Android owns the native surface; renderScale is independent.
    return;
#endif
    if (resolution == windowResolution) return;
    windowResolution = resolution;
    if (resolution <= 0 || resolution >= kWindowResolutionCount) return;

    const auto size = kWindowResolutions[resolution];
    windowWidth = size.width;
    windowHeight = size.height;
#if !defined(__ANDROID__)
    windowWasMaximized = false;
#endif
    if (!fullscreenActive())
    {
        const double start = GetTime();
        if (IsWindowMaximized()) RestoreWindow();
        SetWindowSize(windowWidth, windowHeight);
        TraceLog(LOG_INFO, "VIDEO: window resolution requested (%dx%d, %.2f ms)",
                 windowWidth, windowHeight, (GetTime() - start) * 1000.0);
    }
}

void setFullscreen(bool enabled)
{
    setFullscreen(enabled, false);
}

void setFullscreen(bool enabled, [[maybe_unused]] bool hasVulkanCompanion)
{
#if defined(__ANDROID__)
    (void)enabled; // NativeGameActivity controls immersive mode.
#else
    if (enabled == fullscreenActive()) return;
#if defined(_WIN32) && !defined(__linux__)
    if (traceWindowEnabled()) traceWindowState(enabled ? "before-enter" : "before-exit", true);
#endif
    nextRefreshCheck = 0.0;
    const double start = GetTime();
    const bool compositorPlacesWindow = compositorFullscreen();
    if (enabled)
    {
        restoreFrames = 0;
        windowWasMaximized = IsWindowMaximized();
        if (windowWasMaximized) RestoreWindow();
        windowWidth = GetScreenWidth(); windowHeight = GetScreenHeight();
        if (!compositorPlacesWindow) windowPosition = GetWindowPosition();
#if defined(__linux__) && !defined(_WIN32)
        if (compositorPlacesWindow) ToggleFullscreen();
        else if (!hasVulkanCompanion)
        {
            // X11 panels follow the window manager's fullscreen state. Capture
            // the monitor's mode before raylib requests the window's current size.
            const int monitor = GetCurrentMonitor();
            const int width = GetMonitorWidth(monitor), height = GetMonitorHeight(monitor);
            ToggleFullscreen();
            if (IsWindowFullscreen() && width > 0 && height > 0) SetWindowSize(width, height);
        }
        else
#endif
        {
            ToggleBorderlessWindowed();
            ClearWindowState(FLAG_WINDOW_TOPMOST);
        }
        if (!fullscreenActive() && windowWasMaximized) MaximizeWindow();
    }
    else
    {
#if defined(__linux__) && !defined(_WIN32)
        if (IsWindowFullscreen()) ToggleFullscreen();
        else
#endif
            ToggleBorderlessWindowed();
        SetWindowSize(windowWidth, windowHeight);
        if (!compositorPlacesWindow) SetWindowPosition(static_cast<int>(windowPosition.x), static_cast<int>(windowPosition.y));
        if (windowWasMaximized) MaximizeWindow();
#if defined(__linux__) && !defined(_WIN32)
        // X11 window managers may apply their decorations after this resize.
        // Reapply the content size once those asynchronous events have arrived.
        if (!compositorPlacesWindow && !windowWasMaximized) restoreFrames = 3;
#endif
    }
    TraceLog(LOG_INFO, "VIDEO: fullscreen %s (window %dx%d, render %dx%d, %.2f ms)",
             fullscreenActive() ? "enabled" : "disabled", GetScreenWidth(), GetScreenHeight(),
             GetRenderWidth(), GetRenderHeight(), (GetTime() - start) * 1000.0);
#if defined(_WIN32) && !defined(__linux__)
    if (traceWindowEnabled()) traceWindowState(enabled ? "after-enter" : "after-exit", true);
#endif
#endif
}

void updatePresentation(bool vsync, bool cap30, bool frameGeneration)
{
    updatePresentation(vsync, cap30, frameGeneration, true);
}

void updatePresentation(bool vsync, bool cap30, bool frameGeneration, bool visible)
{
    bool softwareVsync = false;
#if defined(_WIN32) && !defined(__linux__)
    vsyncRecovery.setRequested(vsync);
    softwareVsync = visible && vsyncRecovery.software();
    vsync = vsyncRecovery.hardware();
#endif
    vsync = visible && vsync;
#if defined(__ANDROID__)
    const EGLSurface surface = eglGetCurrentSurface(EGL_DRAW);
    const unsigned int generation = sotcAndroidSurfaceGeneration();
    const int wantedInterval = vsync ? 1 : 0;
    if (surface == EGL_NO_SURFACE)
    {
        swapSurface = EGL_NO_SURFACE;
        swapInterval = -1;
    }
    else if (swapSurface != surface || swapSurfaceGeneration != generation ||
             swapInterval != wantedInterval || IsWindowResized())
    {
        if (eglSwapInterval(eglGetCurrentDisplay(), wantedInterval))
        {
            swapSurface = surface;
            swapSurfaceGeneration = generation;
            swapInterval = wantedInterval;
        }
    }
    // Android's raylib backend does not expose monitor enumeration.
    // Querying refresh through a Java UI thread is unnecessary in this loop.
#endif
    if (restoreFrames > 0 && --restoreFrames == 0)
    {
        const double start = GetTime();
        SetWindowSize(windowWidth, windowHeight);
        SetWindowPosition(static_cast<int>(windowPosition.x), static_cast<int>(windowPosition.y));
        TraceLog(LOG_INFO, "VIDEO: window size restored (%dx%d, %.2f ms)",
                 windowWidth, windowHeight, (GetTime() - start) * 1000.0);
    }
    // Set the swap interval on the presentation context, not the renderer's
    // worker context. raylib reapplies it when changing fullscreen mode.
#if !defined(__ANDROID__)
    if (vsync != IsWindowState(FLAG_VSYNC_HINT))
    {
        if (vsync)
        {
            unsigned int flags = FLAG_VSYNC_HINT;
#if defined(__linux__) && !defined(_WIN32)
            // raylib toggles native fullscreen if this state mask omits it.
            if (IsWindowFullscreen()) flags |= FLAG_FULLSCREEN_MODE;
#endif
            SetWindowState(flags);
        }
        else ClearWindowState(FLAG_VSYNC_HINT);
    }
#endif

    const double now = GetTime();
    if ((vsync || softwareVsync || frameGeneration) && now >= nextRefreshCheck)
    {
#if defined(__ANDROID__)
        refreshRate = static_cast<int>(std::lround(ps2x::android::displayRefreshRate()));
#else
        refreshRate = GetMonitorRefreshRate(GetCurrentMonitor());
#endif
        if (refreshRate <= 0) refreshRate = 60;
        nextRefreshCheck = now + 1.0;
    }
    // Leave headroom above the monitor clock to avoid a second limiter
    // making synchronized swaps miss refreshes. Bound the frame rate even
    // when a driver or virtual display ignores the requested swap interval.
    int limit = presentationLimit(refreshRate, vsync, cap30, frameGeneration);
#if defined(_WIN32) && !defined(__linux__)
    if (softwareVsync)
        limit = softwareVsyncLimit(refreshRate, cap30, frameGeneration);
#endif
    if (limit != frameLimit)
    {
        frameLimit = limit;
        SetTargetFPS(limit);
    }
#if defined(_WIN32) && !defined(__linux__)
    windowVsyncSynchronized.store(vsync && IsWindowFocused(), std::memory_order_relaxed);
    if (traceWindowEnabled()) traceWindowState("state");
#endif
}

Texture2D interpolate(Texture2D previous, Texture2D current)
{
    if (!previous.id || !current.id || previous.width != current.width || previous.height != current.height ||
        !motionShader.initialize(kFrameMotionFragment, "frame generation motion", true) ||
        !midpointShader.initialize(kFrameMidpointFragment, "frame generation resolve", true))
        return {};

    const int columns = (current.width + 15) / 16, rows = (current.height + 15) / 16;
    if (midpointFrame.width != current.width || midpointFrame.height != current.height)
    {
        midpointFrame.release();
        motionField.release();
    }
    if (!motionField.prepare(columns, rows) || !midpointFrame.prepare(current.width, current.height))
        return {};
    motionField.setFilter(TEXTURE_FILTER_BILINEAR);
    midpointFrame.setFilter(TEXTURE_FILTER_BILINEAR);

    const float size[] = {static_cast<float>(current.width), static_cast<float>(current.height)};
    const Rectangle source{0, 0, size[0], size[1]};
    const auto drawTo = [&](const BuiltinShader &program, const Target &target, bool resolve) {
        BeginTextureMode(target.frame);
        BeginShaderMode(program.shader);
        SetShaderValue(program.shader, program.sourceSize, size, SHADER_UNIFORM_VEC2);
        SetShaderValueTexture(program.shader, GetShaderLocation(program.shader, "previousFrame"), previous);
        if (resolve)
            SetShaderValueTexture(program.shader, GetShaderLocation(program.shader, "motionField"), motionField.frame.texture);
        DrawTexturePro(current, source, {0, 0, static_cast<float>(target.width), static_cast<float>(target.height)},
                       {0, 0}, 0, WHITE);
        EndShaderMode();
        EndTextureMode();
    };
    drawTo(motionShader, motionField, false);
    drawTo(midpointShader, midpointFrame, true);
    return midpointFrame.frame.texture;
}

bool shaderActive() { return shader.id != 0; }

bool fxaaAvailable()
{
    return IsWindowReady() && fxaaShader.initialize(kFxaaFragment, "FXAA", true);
}

bool frameGenerationAvailable()
{
    return IsWindowReady() && motionShader.initialize(kFrameMotionFragment, "frame generation motion", true) &&
           midpointShader.initialize(kFrameMidpointFragment, "frame generation resolve", true);
}

bool fsrAvailable()
{
    return IsWindowReady() && easu.initialize(kEasuFragment, "FSR 1 EASU", true) &&
           rcas.initialize(kRcasFragment, "FSR 1 RCAS", false);
}

bool loadShader(const char *path, std::string &error)
{
    error.clear();
    if (!path || !*path)
    {
        if (shader.id) UnloadShader(shader);
        shader = {};
        return true;
    }
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() <= 0 || input.tellg() > 262144)
    {
        error = "Arquivo de shader ausente, vazio ou maior que 256 KiB.";
        return false;
    }
    input.seekg(0);
    const std::string code{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (code.find('\0') != std::string::npos)
    {
        error = "O shader precisa ser um arquivo de texto GLSL.";
        return false;
    }
    Shader candidate = loadPresentationShader(code.c_str());
    // Raylib returns its *valid default shader* on a GLSL compile/link error.
    if (!IsShaderValid(candidate) || candidate.id == rlGetShaderIdDefault())
    {
        error = "O driver rejeitou o shader GLSL 330. Confira a sintaxe e os detalhes no log.";
        if (candidate.id && candidate.id != rlGetShaderIdDefault()) UnloadShader(candidate);
        return false;
    }
    if (shader.id) UnloadShader(shader);
    shader = candidate;
    sourceLocation = GetShaderLocation(shader, "sourceSize");
    outputLocation = GetShaderLocation(shader, "outputSize");
    timeLocation = GetShaderLocation(shader, "time");
    fsrSharpenedLocation = GetShaderLocation(shader, "fsrSharpened");
    return true;
}

void draw(Texture2D texture, int width, int height, bool flipY, int mode, bool upscaleFsr, bool fxaa)
{
    draw(texture, width, height, flipY, mode, PresentedFrame{}, upscaleFsr, fxaa);
}

void draw(Texture2D texture, int width, int height, bool flipY, int mode,
          const PresentedFrame &frame, bool upscaleFsr, bool fxaa, uint64_t hostFrameId)
{
    beginPresentationTimers(frame, hostFrameId);
    const int drawableWidth = std::max(1, GetRenderWidth()), drawableHeight = std::max(1, GetRenderHeight());
    const float aspect = desktop_video::widescreenAppliedAspect.load(std::memory_order_relaxed);
    const Rectangle pixels = destination(drawableWidth, drawableHeight, width, height, mode, aspect);
    const float scaleX = static_cast<float>(std::max(1, GetScreenWidth())) / drawableWidth;
    const float scaleY = static_cast<float>(std::max(1, GetScreenHeight())) / drawableHeight;
    const Rectangle target{pixels.x * scaleX, pixels.y * scaleY, pixels.width * scaleX, pixels.height * scaleY};
    const float outputSize[]{pixels.width, pixels.height};
    Rectangle source{0, 0, static_cast<float>(width), static_cast<float>(flipY ? -height : height)};
    const int outputWidth = std::max(1, static_cast<int>(std::lround(outputSize[0])));
    const int outputHeight = std::max(1, static_cast<int>(std::lround(outputSize[1])));
    const bool needsUpscale = upscaleFsr && mode != hostmenu::kScreenInteger &&
        outputWidth >= width && outputHeight >= height && (outputWidth > width || outputHeight > height);

    std::array<Pass, 3> passes{};
    int passCount = 0;
    if (needsUpscale && easu.initialize(kEasuFragment, "FSR 1 EASU", true)
                     && rcas.initialize(kRcasFragment, "FSR 1 RCAS", false))
    {
        width = outputWidth;
        height = outputHeight;
        passes[passCount++] = {&easu, width, height};
        passes[passCount++] = {&rcas, width, height};
    }
    else if ((outputWidth < width || outputHeight < height) &&
             area.initialize(kAreaFragment, "supersampling resolve", true, true))
    {
        // Resolve only the axes that actually shrink, even for mixed-aspect
        // presentation. Magnification on the remaining axis happens last.
        if (outputWidth < width)
        {
            width = outputWidth;
            passes[passCount++] = {&area, width, height};
        }
        if (outputHeight < height)
        {
            height = outputHeight;
            passes[passCount++] = {&area, width, height};
        }
    }
    if (fxaa && fxaaAvailable()) passes[passCount++] = {&fxaaShader, width, height};

    // A full-size last pass can go straight to a pixel-aligned window.
    const auto pixelAligned = [](float x) { return std::abs(x - std::round(x)) < 0.001f; };
    const bool direct = passCount > 0 && !shader.id && width == outputWidth && height == outputHeight &&
        pixelAligned(pixels.x) && pixelAligned(pixels.y) &&
        pixelAligned(outputSize[0]) && pixelAligned(outputSize[1]);
    const int offscreenPasses = passCount - (direct ? 1 : 0);
    // Reuse the EASU buffer for FXAA when a user shader also needs the output.
    const bool reuseFirst = offscreenPasses == 3 && passes[0].width == passes[2].width && passes[0].height == passes[2].height;
    const int targetCount = offscreenPasses - (reuseFirst ? 1 : 0);
    const bool integerMagnification = mode == hostmenu::kScreenInteger && outputWidth >= width && outputHeight >= height;
    static const bool cacheFilters = [] {
        const char *value = std::getenv("SOTC_PRESENT_CACHE");
#if defined(_WIN32)
        return value && std::strcmp(value, "1") == 0;
#else
        return !value || value[0] != '0';
#endif
    }();
    // GS uploads can overwrite a texture in place. Native and generated
    // pictures have a revision that identifies the pixels of a held picture.
    const bool cacheable = cacheFilters && offscreenPasses != 0 && frame.revision != 0 &&
        (frame.source == FrameSource::Native || frame.source == FrameSource::Generated);
    const FilterInput input{frame, texture.id, texture.width, texture.height,
                            static_cast<int>(source.width), static_cast<int>(source.height),
                            outputWidth, outputHeight, passes, offscreenPasses, integerMagnification};

    int fsrSharpened = 0;
    if (prepareTargets(passes, targetCount))
    {
        if (cacheable && lastFilteredFrame && input == lastFilteredFrame->input)
        {
            texture = lastFilteredFrame->texture;
            source = lastFilteredFrame->source;
            fsrSharpened = lastFilteredFrame->fsrSharpened;
        }
        else
        {
            for (int i = 0; i < offscreenPasses; ++i)
            {
                const Pass &pass = passes[i];
                auto &buffer = targets[reuseFirst && i == 2 ? 0 : i];
                const Rectangle passTarget{0, 0, static_cast<float>(pass.width), static_cast<float>(pass.height)};
                buffer.setFilter(integerMagnification ? TEXTURE_FILTER_POINT : TEXTURE_FILTER_BILINEAR);
                BeginTextureMode(buffer.frame);
                rlDisableColorBlend();
                drawPass(pass, texture, source, passTarget);
                if (pass.program == &rcas) fsrSharpened = 1;
                EndTextureMode();
                rlEnableColorBlend();
                texture = buffer.frame.texture;
                source = {0, 0, passTarget.width, -passTarget.height};
            }
            if (cacheable)
                lastFilteredFrame = FilterOutput{input, texture, source, fsrSharpened};
            else
                lastFilteredFrame.reset();
        }
        if (direct)
        {
            drawPass(passes[passCount - 1], texture, source, target);
            return;
        }
    }
    else
        lastFilteredFrame.reset();
    if (presentationTimers.available()) rlDrawRenderBatchActive();
    const bool timer = presentationTimers.begin(shader.id ? "user_shader" : "final_blit");
    if (shader.id)
    {
        const float sourceSize[]{source.width, std::abs(source.height)};
        const float seconds = static_cast<float>(GetTime());
        if (sourceLocation >= 0) SetShaderValue(shader, sourceLocation, sourceSize, SHADER_UNIFORM_VEC2);
        if (outputLocation >= 0) SetShaderValue(shader, outputLocation, outputSize, SHADER_UNIFORM_VEC2);
        if (timeLocation >= 0) SetShaderValue(shader, timeLocation, &seconds, SHADER_UNIFORM_FLOAT);
        if (fsrSharpenedLocation >= 0) SetShaderValue(shader, fsrSharpenedLocation, &fsrSharpened, SHADER_UNIFORM_INT);
        BeginShaderMode(shader);
    }
    DrawTexturePro(texture, source, target, {0, 0}, 0, WHITE);
    if (shader.id) EndShaderMode();
    if (timer)
    {
        // Without a custom shader, DrawTexturePro leaves vertices in Raylib's
        // batch. These profiling-only flushes don't affect the normal path.
        rlDrawRenderBatchActive();
        presentationTimers.end();
    }
}

void shutdown()
{
    if (presentationTimers.attempted() && timerContext && currentTimerContext() == timerContext)
        presentationTimers.shutdown();
    else
        presentationTimers.abandon();
    timerContext = 0;
    timerFrame = 0;
    if (shader.id) UnloadShader(shader);
    shader = {};
    easu.release();
    rcas.release();
    area.release();
    fxaaShader.release();
    motionShader.release();
    midpointShader.release();
    motionField.release();
    midpointFrame.release();
    for (auto &target : targets) target.release();
    lastFilteredFrame.reset();
    overTargetBudget = false;
    windowResolution = 0;
    restoreFrames = frameLimit = 0;
    nextRefreshCheck = 0.0;
#if defined(_WIN32) && !defined(__linux__)
    lastWindowTrace.reset();
    vsyncRecovery = {};
    windowVsyncSynchronized.store(false, std::memory_order_relaxed);
#endif
#if defined(__ANDROID__)
    swapSurface = EGL_NO_SURFACE;
    swapInterval = -1;
#endif
}
}
#endif
