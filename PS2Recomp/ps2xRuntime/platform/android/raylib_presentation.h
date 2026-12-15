#pragma once

#include <android/native_window.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum SotcAndroidPresentationEvent
{
    SOTC_ANDROID_WINDOW_AVAILABLE,
    SOTC_ANDROID_WINDOW_REMOVED,
    SOTC_ANDROID_ACTIVITY_RESUMED,
    SOTC_ANDROID_ACTIVITY_PAUSED,
    SOTC_ANDROID_EVENTS_POLLED,
};

typedef void (*SotcAndroidPresentationCallback)(enum SotcAndroidPresentationEvent event, ANativeWindow *window);

// These functions are called only by the native activity's host loop, where
// the raylib EGL context and Android native app glue callbacks are owned.
ANativeWindow *sotcAndroidNativeWindow(void);
bool sotcAndroidActivityResumed(void);
bool sotcAndroidEglWindowDetached(void);
bool sotcAndroidDetachEglWindow(void);
bool sotcAndroidRestoreEglWindow(void);
void sotcAndroidWaitForInputEvents(void);
void sotcAndroidSetPresentationCallback(SotcAndroidPresentationCallback callback);
void sotcAndroidRequestClose(void);

#ifdef __cplusplus
}
#endif
