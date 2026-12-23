// Included by raylib's Android platform implementation.
#include "raylib_presentation.h"

static bool sotcEglWindowDetached;
static bool sotcActivityResumed;
static int sotcInputPollTimeout;
static SotcAndroidPresentationCallback sotcPresentationCallback;

ANativeWindow *sotcAndroidNativeWindow(void)
{
    return platform.app ? platform.app->window : NULL;
}

bool sotcAndroidActivityResumed(void)
{
    return sotcActivityResumed;
}

bool sotcAndroidEglWindowDetached(void)
{
    return sotcEglWindowDetached;
}

static int sotcAndroidTakeInputPollTimeout(void)
{
    const int timeout = sotcInputPollTimeout;
    sotcInputPollTimeout = 0;
    return timeout;
}

void sotcAndroidWaitForInputEvents(void)
{
    // Wait for the first event, then drain queued events without blocking so
    // the host can recheck pause/stop even when a wake also delivered an event.
    sotcInputPollTimeout = -1;
    PollInputEvents();
}

void sotcAndroidSetPresentationCallback(SotcAndroidPresentationCallback callback)
{
    sotcPresentationCallback = callback;
}

void sotcAndroidRequestClose(void)
{
    CORE.Window.shouldClose = true;
}

bool sotcAndroidDetachEglWindow(void)
{
    if (sotcEglWindowDetached || platform.surface == EGL_NO_SURFACE || sotcAndroidNativeWindow() == NULL)
        return false;

    const EGLint attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    EGLSurface offscreen = eglCreatePbufferSurface(platform.device, platform.config, attributes);
    if (offscreen == EGL_NO_SURFACE)
        return false;
    if (!eglMakeCurrent(platform.device, offscreen, offscreen, platform.context))
    {
        eglDestroySurface(platform.device, offscreen);
        return false;
    }
    if (!eglDestroySurface(platform.device, platform.surface))
    {
        if (!eglMakeCurrent(platform.device, platform.surface, platform.surface, platform.context))
            sotcAndroidRequestClose();
        eglDestroySurface(platform.device, offscreen);
        return false;
    }

    platform.surface = offscreen;
    sotcEglWindowDetached = true;
    return true;
}

bool sotcAndroidRestoreEglWindow(void)
{
    if (!sotcEglWindowDetached)
        return true;

    ANativeWindow *window = sotcAndroidNativeWindow();
    if (!window)
        return false;
    EGLint format = 0;
    eglGetConfigAttrib(platform.device, platform.config, EGL_NATIVE_VISUAL_ID, &format);
    ANativeWindow_setBuffersGeometry(window,
        platform.nativeWindowSize ? 0 : CORE.Window.render.width,
        platform.nativeWindowSize ? 0 : CORE.Window.render.height, format);

    EGLSurface surface = eglCreateWindowSurface(platform.device, platform.config, window, NULL);
    if (surface == EGL_NO_SURFACE)
        return false;
    if (!eglMakeCurrent(platform.device, surface, surface, platform.context))
    {
        eglDestroySurface(platform.device, surface);
        return false;
    }

    eglDestroySurface(platform.device, platform.surface);
    platform.surface = surface;
    sotcEglWindowDetached = false;
    return true;
}

static bool sotcAndroidDispatchPresentationEvent(struct android_app *app, int32_t cmd)
{
    switch (cmd)
    {
        case APP_CMD_RESUME:
            sotcActivityResumed = true;
            if (sotcPresentationCallback)
                sotcPresentationCallback(SOTC_ANDROID_ACTIVITY_RESUMED, app->window);
            break;
        case APP_CMD_PAUSE:
        case APP_CMD_STOP:
            sotcActivityResumed = false;
            if (sotcPresentationCallback)
                sotcPresentationCallback(SOTC_ANDROID_ACTIVITY_PAUSED, app->window);
            break;
        case APP_CMD_INIT_WINDOW:
            if (!sotcEglWindowDetached)
                break;
            if (app->window)
            {
                ++sotcSurfaceGeneration;
                if (sotcPresentationCallback)
                    sotcPresentationCallback(SOTC_ANDROID_WINDOW_AVAILABLE, app->window);
            }
            return true;
        case APP_CMD_TERM_WINDOW:
            if (sotcPresentationCallback)
                sotcPresentationCallback(SOTC_ANDROID_WINDOW_REMOVED, NULL);
            return sotcEglWindowDetached;
        case APP_CMD_DESTROY:
            if (sotcPresentationCallback)
                sotcPresentationCallback(SOTC_ANDROID_WINDOW_REMOVED, NULL);
            break;
        default:
            break;
    }
    return false;
}
