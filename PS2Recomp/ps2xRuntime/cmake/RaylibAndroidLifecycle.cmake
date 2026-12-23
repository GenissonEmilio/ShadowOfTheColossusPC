# Adjust raylib 5.5's Android lifecycle, window size and audio shutdown.
function(replace_android_source old new)
    string(FIND "${source}" "${old}" old_pos)
    if(old_pos EQUAL -1)
        string(FIND "${source}" "${new}" new_pos)
        if(new_pos EQUAL -1)
            message(FATAL_ERROR "Unexpected raylib source in ${path}: ${old}")
        endif()
    else()
        string(REPLACE "${old}" "${new}" source "${source}")
        set(source "${source}" PARENT_SCOPE)
    endif()
endfunction()

set(path "${RAYLIB_SOURCE_DIR}/src/platforms/rcore_android.c")
file(READ "${path}" original)
string(REPLACE "\r\n" "\n" source "${original}")

replace_android_source([=[    int type = AInputEvent_getType(event);
    int source = AInputEvent_getSource(event);]=] [=[    int type = AInputEvent_getType(event);
    // NativeActivity receives controller input before the Java window callback.
    // An unhandled result forwards it to the Android controller mapper.
    int source = AInputEvent_getSource(event);
    if (((source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) ||
        ((source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) ||
        ((source & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD))
        return 0;]=])

replace_android_source([=[    // Set desired windows flags before initializing anything
    ANativeActivity_setWindowFlags(platform.app->activity, AWINDOW_FLAG_FULLSCREEN, 0);  //AWINDOW_FLAG_SCALED, AWINDOW_FLAG_DITHER]=]
    [=[    // The Android activity manages system bars for its current window mode.]=])

replace_android_source([=[        EGL_CONTEXT_CLIENT_VERSION, 2,]=]
    [=[        EGL_CONTEXT_CLIENT_VERSION, (rlGetVersion() == RL_OPENGL_ES_30) ? 3 : 2,]=])

replace_android_source([=[static PlatformData platform = { 0 };   // Platform specific data

//----------------------------------------------------------------------------------]=] [=[static PlatformData platform = { 0 };   // Platform specific data

// The presentation loop runs on this same thread. A resize flag or EGL handle
// alone cannot identify a surface replaced while the host loop is paused.
static unsigned int sotcSurfaceGeneration = 0;
unsigned int sotcAndroidSurfaceGeneration(void) { return sotcSurfaceGeneration; }

//----------------------------------------------------------------------------------]=])

replace_android_source([=[        case APP_CMD_INIT_WINDOW:
        {
            if (app->window != NULL)
            {
                if (platform.contextRebindRequired)]=] [=[        case APP_CMD_INIT_WINDOW:
        {
            if (app->window != NULL)
            {
                ++sotcSurfaceGeneration;
                if (platform.contextRebindRequired)]=])

replace_android_source([=[    while (!app->destroyRequested)
    {
        // Poll all events until we reach return value TIMEOUT, meaning no events left to process
        while ((pollResult = ALooper_pollOnce(0, NULL, &pollEvents, (void **)&platform.source)) > ALOOPER_POLL_TIMEOUT)
        {
            if (platform.source != NULL) platform.source->process(app, platform.source);
        }
    }]=] [=[    while (!app->destroyRequested)
    {
        pollResult = ALooper_pollOnce(-1, NULL, &pollEvents, (void **)&platform.source);
        if (pollResult >= 0 && platform.source != NULL) platform.source->process(app, platform.source);
    }]=])

set(android_host_poll [=[    // The host chooses whether to wait for the first event.
    while ((pollResult = ALooper_pollOnce(sotcAndroidTakeInputPollTimeout(), NULL, &pollEvents, (void**)&platform.source)) >= 0)]=])
# Also update raylib sources already patched by an earlier configuration.
string(REPLACE [=[    // The application may pause its guest while continuing to dispatch window events.
    while ((pollResult = ALooper_pollOnce(0, NULL, &pollEvents, (void**)&platform.source)) >= 0)]=] "${android_host_poll}" source "${source}")
replace_android_source([=[    // NOTE: Activity is paused if not enabled (platform.appEnabled)
    while ((pollResult = ALooper_pollOnce(platform.appEnabled? 0 : -1, NULL, &pollEvents, (void**)&platform.source)) > ALOOPER_POLL_TIMEOUT)]=] "${android_host_poll}")

replace_android_source([=[        // NOTE: Allow closing the window in case a configuration change happened.
        // The android_main function should be allowed to return to its caller in order for the
        // Android OS to relaunch the activity.
        if (platform.app->destroyRequested != 0)
        {
            CORE.Window.shouldClose = true;
        }]=] [=[        if (platform.app->destroyRequested != 0)
        {
            CORE.Window.shouldClose = true;
            return;
        }]=])

replace_android_source([=[    while (!CORE.Window.ready)
    {
        // Process events until we reach TIMEOUT, which indicates no more events queued.
        while ((pollResult = ALooper_pollOnce(0, NULL, &pollEvents, (void**)&platform.source)) > ALOOPER_POLL_TIMEOUT)
        {
            // Process this event
            if (platform.source != NULL) platform.source->process(platform.app, platform.source);

            // NOTE: It's highly likely destroyRequested will never be non-zero at the start of the activity lifecycle.
            //if (platform.app->destroyRequested != 0) CORE.Window.shouldClose = true;
        }
    }

    return 0;]=] [=[    while (!CORE.Window.ready && !CORE.Window.shouldClose && !platform.app->destroyRequested)
    {
        pollResult = ALooper_pollOnce(-1, NULL, &pollEvents, (void **)&platform.source);
        if (pollResult >= 0 && platform.source != NULL) platform.source->process(platform.app, platform.source);
    }
    if (!CORE.Window.ready)
    {
        ClosePlatform();
        return -1;
    }

    return 0;]=])

replace_android_source([=[                    InitGraphicsDevice();]=] [=[                    if (InitGraphicsDevice() != 0)
                    {
                        CORE.Window.shouldClose = true;
                        return;
                    }]=])

replace_android_source([=[                    eglMakeCurrent(platform.device, platform.surface, platform.surface, platform.context);

                    platform.contextRebindRequired = false;]=] [=[                    if (platform.surface == EGL_NO_SURFACE ||
                        !eglMakeCurrent(platform.device, platform.surface, platform.surface, platform.context))
                    {
                        TRACELOG(LOG_ERROR, "DISPLAY: Failed to rebind the Android surface");
                        CORE.Window.shouldClose = true;
                        return;
                    }
                    platform.contextRebindRequired = false;]=])

replace_android_source([=[    // Display data
    EGLDisplay device;]=] [=[    bool nativeWindowSize;               // Let Android size the window's buffers

    EGLDisplay device;]=])

replace_android_source([=[void PollInputEvents(void)
{
#if defined(SUPPORT_GESTURES_SYSTEM)]=] [=[void PollInputEvents(void)
{
    CORE.Window.resizedLastFrame = false;
#if defined(SUPPORT_GESTURES_SYSTEM)]=])

replace_android_source([=[    // Initialize display basic configuration
    //----------------------------------------------------------------------------]=] [=[    platform.nativeWindowSize = (CORE.Window.screen.width == 0 && CORE.Window.screen.height == 0);

    // Initialize display configuration
    //----------------------------------------------------------------------------]=])

replace_android_source([=[    ANativeWindow_setBuffersGeometry(platform.app->window, CORE.Window.render.width, CORE.Window.render.height, displayFormat);
    //ANativeWindow_setBuffersGeometry(platform.app->window, 0, 0, displayFormat);       // Force use of native display size]=] [=[    ANativeWindow_setBuffersGeometry(platform.app->window,
        platform.nativeWindowSize ? 0 : CORE.Window.render.width,
        platform.nativeWindowSize ? 0 : CORE.Window.render.height, displayFormat);]=])

replace_android_source([=[// ANDROID: Process activity lifecycle commands
static void AndroidCommandCallback(struct android_app *app, int32_t cmd)]=] [=[// Refresh native-size raylib windows on the thread owning the EGL context.
static void AndroidUpdateNativeViewport(void)
{
    if (!platform.nativeWindowSize || platform.app->window == NULL ||
        platform.surface == EGL_NO_SURFACE || eglGetCurrentSurface(EGL_DRAW) != platform.surface)
        return;

    const int width = ANativeWindow_getWidth(platform.app->window);
    const int height = ANativeWindow_getHeight(platform.app->window);
    if (width <= 0 || height <= 0 || (width == CORE.Window.screen.width && height == CORE.Window.screen.height))
        return;

    CORE.Window.display = CORE.Window.screen = (Size){ width, height };
    CORE.Window.currentFbo = CORE.Window.screen;
    CORE.Window.renderOffset = (Point){ 0, 0 };
    CORE.Window.screenScale = MatrixIdentity();
    SetupViewport(width, height);
    rlSetFramebufferWidth(width);
    rlSetFramebufferHeight(height);
    CORE.Window.resizedLastFrame = true;
}

// ANDROID: Process lifecycle and window-size commands
static void AndroidCommandCallback(struct android_app *app, int32_t cmd)]=])

replace_android_source([=[                        CORE.Window.render.width + CORE.Window.renderOffset.x,
                        CORE.Window.render.height + CORE.Window.renderOffset.y,
                        displayFormat);]=] [=[                        platform.nativeWindowSize ? 0 : CORE.Window.render.width + CORE.Window.renderOffset.x,
                        platform.nativeWindowSize ? 0 : CORE.Window.render.height + CORE.Window.renderOffset.y,
                        displayFormat);]=])

replace_android_source([=[                    platform.contextRebindRequired = false;
                }
                else]=] [=[                    platform.contextRebindRequired = false;
                    AndroidUpdateNativeViewport();
                }
                else]=])

replace_android_source([=[        } break;
        case APP_CMD_GAINED_FOCUS:
        {
            platform.appEnabled = true;]=] [=[        } break;
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_CONTENT_RECT_CHANGED:
            AndroidUpdateNativeViewport();
            break;
        case APP_CMD_GAINED_FOCUS:
        {
            platform.appEnabled = true;]=])

target_include_directories(raylib PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../platform/android")
replace_android_source([=[// Local Variables Definition
//----------------------------------------------------------------------------------
#define KEYCODE_MAP_SIZE 162]=] [=[// Local Variables Definition
//----------------------------------------------------------------------------------
#include "raylib_presentation.inc"

#define KEYCODE_MAP_SIZE 162]=])

replace_android_source([=[static void AndroidCommandCallback(struct android_app *app, int32_t cmd)
{
    switch (cmd)]=] [=[static void AndroidCommandCallback(struct android_app *app, int32_t cmd)
{
    if (sotcAndroidDispatchPresentationEvent(app, cmd))
    {
        if (cmd == APP_CMD_INIT_WINDOW)
            AndroidUpdateNativeViewport();
        return;
    }
    switch (cmd)]=])

replace_android_source([=[void SwapScreenBuffer(void)
{
    eglSwapBuffers(platform.device, platform.surface);
}]=] [=[void SwapScreenBuffer(void)
{
    if (!sotcEglWindowDetached)
        eglSwapBuffers(platform.device, platform.surface);
}]=])

replace_android_source([=[    }
}

//----------------------------------------------------------------------------------
// Module Internal Functions Definition
//----------------------------------------------------------------------------------

// Initialize platform: graphics, inputs and more]=] [=[    }
    if (sotcPresentationCallback)
        sotcPresentationCallback(SOTC_ANDROID_EVENTS_POLLED, platform.app->window);
}

//----------------------------------------------------------------------------------
// Module Internal Functions Definition
//----------------------------------------------------------------------------------

// Initialize platform: graphics, inputs and more]=])

replace_android_source([=[void ClosePlatform(void)
{
    // Close surface, context and display]=] [=[void ClosePlatform(void)
{
    sotcEglWindowDetached = false;
    sotcActivityResumed = false;
    sotcPresentationCallback = NULL;
    // Close surface, context and display]=])

replace_android_source([=[    const EGLint framebufferAttribs[] =
    {
        EGL_RENDERABLE_TYPE,]=] [=[    EGLint framebufferAttribs[] =
    {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE,]=])

replace_android_source([=[    // Get an appropriate EGL framebuffer configuration
    eglChooseConfig(platform.device, framebufferAttribs, &platform.config, 1, &numConfigs);]=] [=[    // The direct Vulkan diagnostic keeps this GLES context alive on a pbuffer.
    const char *vulkanDirect = getenv("SOTC_ANDROID_VULKAN_DIRECT");
    if (vulkanDirect && strcmp(vulkanDirect, "1") == 0)
        framebufferAttribs[1] |= EGL_PBUFFER_BIT;
    if (!eglChooseConfig(platform.device, framebufferAttribs, &platform.config, 1, &numConfigs) || numConfigs == 0)
    {
        framebufferAttribs[1] = EGL_WINDOW_BIT;
        if (!eglChooseConfig(platform.device, framebufferAttribs, &platform.config, 1, &numConfigs) || numConfigs == 0)
        {
            TRACELOG(LOG_ERROR, "DISPLAY: Failed to choose an EGL window configuration");
            return -1;
        }
    }]=])

if(NOT source STREQUAL original)
    file(WRITE "${path}" "${source}")
endif()

set(path "${RAYLIB_SOURCE_DIR}/src/rlgl.h")
file(READ "${path}" original)
string(REPLACE "\r\n" "\n" source "${original}")

# Android exports the GLES3 core entry point. Extension entry points may
# require runtime lookup and cannot be linked directly against libGLESv3.
replace_android_source([=[#if defined(GRAPHICS_API_OPENGL_ES3)
                GL_COLOR_ATTACHMENT0_EXT,
                GL_COLOR_ATTACHMENT1_EXT,
                GL_COLOR_ATTACHMENT2_EXT,
                GL_COLOR_ATTACHMENT3_EXT,
                GL_COLOR_ATTACHMENT4_EXT,
                GL_COLOR_ATTACHMENT5_EXT,
                GL_COLOR_ATTACHMENT6_EXT,
                GL_COLOR_ATTACHMENT7_EXT,
#else
                GL_COLOR_ATTACHMENT0,
                GL_COLOR_ATTACHMENT1,
                GL_COLOR_ATTACHMENT2,
                GL_COLOR_ATTACHMENT3,
                GL_COLOR_ATTACHMENT4,
                GL_COLOR_ATTACHMENT5,
                GL_COLOR_ATTACHMENT6,
                GL_COLOR_ATTACHMENT7,
#endif
            };

#if defined(GRAPHICS_API_OPENGL_ES3)
            glDrawBuffersEXT(count, buffers);
#else
            glDrawBuffers(count, buffers);
#endif]=] [=[                GL_COLOR_ATTACHMENT0,
                GL_COLOR_ATTACHMENT1,
                GL_COLOR_ATTACHMENT2,
                GL_COLOR_ATTACHMENT3,
                GL_COLOR_ATTACHMENT4,
                GL_COLOR_ATTACHMENT5,
                GL_COLOR_ATTACHMENT6,
                GL_COLOR_ATTACHMENT7,
            };

            glDrawBuffers(count, buffers);]=])

if(NOT source STREQUAL original)
    file(WRITE "${path}" "${source}")
endif()

set(path "${RAYLIB_SOURCE_DIR}/src/rcore.c")
file(READ "${path}" original)
string(REPLACE "\r\n" "\n" source "${original}")

replace_android_source([=[    InitPlatform();
    //--------------------------------------------------------------]=] [=[    if (InitPlatform() != 0) return;
    //--------------------------------------------------------------]=])

# The frame limiter spun on a CPU core for the last 5% of every wait, which
# kept a fast core awake on phones. Sleep the whole wait instead.
replace_android_source([=[    #if defined(SUPPORT_PARTIALBUSY_WAIT_LOOP)
        double sleepSeconds = seconds - seconds*0.05;  // NOTE: We reserve a percentage of the time for busy waiting
    #else]=] [=[    #if defined(SUPPORT_PARTIALBUSY_WAIT_LOOP) && !defined(PLATFORM_ANDROID)
        double sleepSeconds = seconds - seconds*0.05;  // NOTE: We reserve a percentage of the time for busy waiting
    #else]=])
replace_android_source([=[    #if defined(SUPPORT_PARTIALBUSY_WAIT_LOOP)
        while (GetTime() < destinationTime) { }
    #endif
#endif]=] [=[    #if defined(SUPPORT_PARTIALBUSY_WAIT_LOOP) && !defined(PLATFORM_ANDROID)
        while (GetTime() < destinationTime) { }
    #endif
#endif]=])

if(NOT source STREQUAL original)
    file(WRITE "${path}" "${source}")
endif()

set(path "${RAYLIB_SOURCE_DIR}/src/raudio.c")
file(READ "${path}" original)
string(REPLACE "\r\n" "\n" source "${original}")

# Backport raylib #6039. Audio callbacks can lock the mixer until the device stops.
replace_android_source([=[        ma_mutex_uninit(&AUDIO.System.lock);
        ma_device_uninit(&AUDIO.System.device);
        ma_context_uninit(&AUDIO.System.context);]=] [=[        ma_device_uninit(&AUDIO.System.device);
        ma_mutex_uninit(&AUDIO.System.lock);
        ma_context_uninit(&AUDIO.System.context);]=])

if(NOT source STREQUAL original)
    file(WRITE "${path}" "${source}")
endif()
