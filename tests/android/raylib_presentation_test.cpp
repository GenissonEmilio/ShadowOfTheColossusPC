#include <assert.h>
#include <stddef.h>
#include <stdint.h>

// Minimal raylib and EGL stand-ins so the production platform helpers can be
// exercised without a server, an Android framework, or a graphics driver.
struct ANativeWindow {};
struct android_app { ANativeWindow *window; };
using EGLint = int;
using EGLSurface = int;
constexpr EGLSurface EGL_NO_SURFACE = 0;
enum { EGL_WIDTH, EGL_HEIGHT, EGL_NONE, EGL_NATIVE_VISUAL_ID };
enum { APP_CMD_RESUME, APP_CMD_PAUSE, APP_CMD_STOP, APP_CMD_INIT_WINDOW, APP_CMD_TERM_WINDOW, APP_CMD_DESTROY };

static struct
{
    android_app *app;
    EGLSurface surface;
    int device, config, context;
    bool nativeWindowSize;
} platform;
static struct
{
    struct
    {
        bool shouldClose;
        struct { int width, height; } render;
    } Window;
} CORE;
static unsigned int sotcSurfaceGeneration;
static bool failSurface;
static bool failMakeCurrent;

static EGLSurface eglCreatePbufferSurface(int, int, const EGLint *attributes)
{
    assert(attributes[1] == 1 && attributes[3] == 1);
    return 2;
}
static bool eglMakeCurrent(int, EGLSurface, EGLSurface, int) { return !failMakeCurrent; }
static bool eglDestroySurface(int, EGLSurface) { return true; }
static void eglGetConfigAttrib(int, int, EGLint, EGLint *format) { *format = 1; }
static void ANativeWindow_setBuffersGeometry(ANativeWindow *, int width, int height, EGLint)
{
    assert(width == 0 && height == 0);
}
static EGLSurface eglCreateWindowSurface(int, int, ANativeWindow *, void *)
{
    return failSurface ? EGL_NO_SURFACE : 3;
}

static void PollInputEvents();
#include "../../PS2Recomp/ps2xRuntime/platform/android/raylib_presentation.inc"

static SotcAndroidPresentationEvent lastEvent;
static int pendingCommand = -1;
static int pollTimeout;

static void PollInputEvents()
{
    pollTimeout = sotcAndroidTakeInputPollTimeout();
    if (pendingCommand >= 0)
    {
        sotcAndroidDispatchPresentationEvent(platform.app, pendingCommand);
        pendingCommand = -1;
        assert(sotcAndroidTakeInputPollTimeout() == 0);
    }
}

int main()
{
    ANativeWindow window;
    android_app app{&window};
    platform.app = &app;
    platform.surface = 1;
    platform.nativeWindowSize = true;
    sotcAndroidSetPresentationCallback([](SotcAndroidPresentationEvent event, ANativeWindow *eventWindow)
    {
        assert(eventWindow == (event == SOTC_ANDROID_WINDOW_REMOVED ? nullptr : platform.app->window));
        lastEvent = event;
    });

    // An explicit wake may arrive on its own, or with a pending command.
    PollInputEvents();
    assert(pollTimeout == 0);
    sotcAndroidWaitForInputEvents();
    assert(pollTimeout == -1);
    PollInputEvents();
    assert(pollTimeout == 0);

    failMakeCurrent = true;
    assert(!sotcAndroidDetachEglWindow() && !sotcAndroidEglWindowDetached());
    failMakeCurrent = false;
    assert(sotcAndroidDetachEglWindow() && sotcAndroidEglWindowDetached());
    assert(platform.surface == 2);

    pendingCommand = APP_CMD_PAUSE;
    sotcAndroidWaitForInputEvents();
    assert(pollTimeout == -1 && !sotcAndroidActivityResumed() && lastEvent == SOTC_ANDROID_ACTIVITY_PAUSED);
    assert(sotcAndroidDispatchPresentationEvent(&app, APP_CMD_TERM_WINDOW));
    assert(lastEvent == SOTC_ANDROID_WINDOW_REMOVED);
    assert(sotcAndroidDispatchPresentationEvent(&app, APP_CMD_INIT_WINDOW));
    assert(lastEvent == SOTC_ANDROID_WINDOW_AVAILABLE && sotcSurfaceGeneration == 1);
    pendingCommand = APP_CMD_RESUME;
    sotcAndroidWaitForInputEvents();
    assert(pollTimeout == -1 && sotcAndroidActivityResumed() && lastEvent == SOTC_ANDROID_ACTIVITY_RESUMED);
    assert(sotcAndroidEglWindowDetached());

    failSurface = true;
    assert(!sotcAndroidRestoreEglWindow() && sotcAndroidEglWindowDetached());
    failSurface = false;
    assert(sotcAndroidRestoreEglWindow() && !sotcAndroidEglWindowDetached());
    assert(platform.surface == 3);
    assert(!sotcAndroidDispatchPresentationEvent(&app, APP_CMD_TERM_WINDOW));
    assert(lastEvent == SOTC_ANDROID_WINDOW_REMOVED);
    sotcAndroidRequestClose();
    assert(CORE.Window.shouldClose);
}
