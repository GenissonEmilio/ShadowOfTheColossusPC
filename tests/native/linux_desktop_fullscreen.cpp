#include "desktop_widescreen.h"

#if __has_include("GLFW/glfw3.h")
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#endif

#include <cassert>
#include <cstdio>

namespace
{
    constexpr int monitorWidth = 1366, monitorHeight = 768;
    int width = 1024, height = 720;
    int modeWidth = monitorWidth, modeHeight = monitorHeight;
    Vector2 position{85, 40};
    unsigned int windowFlags = 0;
}

bool IsWindowState(unsigned int mask) { return (windowFlags & mask) != 0; }
#if defined(GLFW_PLATFORM_WAYLAND)
int glfwGetPlatform() { return GLFW_PLATFORM_X11; }
#endif
bool IsWindowFullscreen() { return IsWindowState(FLAG_FULLSCREEN_MODE); }
bool IsWindowMaximized() { return false; }
void RestoreWindow() {}
void MaximizeWindow() {}
void ClearWindowState(unsigned int mask) { windowFlags &= ~mask; }
void SetTargetFPS(int) {}

int GetScreenWidth() { return width; }
int GetScreenHeight() { return height; }
int GetRenderWidth() { return width; }
int GetRenderHeight() { return height; }
int GetCurrentMonitor() { return 1; }
int GetMonitorWidth(int monitor) { assert(monitor == 1); return modeWidth; }
int GetMonitorHeight(int monitor) { assert(monitor == 1); return modeHeight; }
int GetMonitorRefreshRate(int monitor) { assert(monitor == 1); return 60; }
Vector2 GetWindowPosition() { return position; }
double GetTime() { return 1.0; }
void TraceLog(int, const char *, ...) {}

void SetWindowPosition(int x, int y)
{
    position = {static_cast<float>(x), static_cast<float>(y)};
}

void SetWindowSize(int w, int h)
{
    width = w;
    height = h;
    if (IsWindowFullscreen())
    {
        modeWidth = w;
        modeHeight = h;
    }
}

void ToggleFullscreen()
{
    windowFlags ^= FLAG_FULLSCREEN_MODE;
    if (IsWindowFullscreen())
    {
        // Raylib first attaches the window at its current size.
        modeWidth = width;
        modeHeight = height;
        SetWindowPosition(0, 0);
    }
    else
    {
        modeWidth = monitorWidth;
        modeHeight = monitorHeight;
    }
}

void ToggleBorderlessWindowed()
{
    // The reported X11 window manager can retain a windowed size for this mode.
    windowFlags ^= FLAG_BORDERLESS_WINDOWED_MODE;
}

void SetWindowState(unsigned int flags)
{
    if (IsWindowFullscreen() != ((flags & FLAG_FULLSCREEN_MODE) != 0)) ToggleFullscreen();
    windowFlags |= flags & FLAG_VSYNC_HINT;
}

int main()
{
    using namespace desktop_video;

    for (const int preset : {3, 4})
    {
        setWindowResolution(preset);
        setFullscreen(true);
        updatePresentation(true, false);
        assert(IsWindowFullscreen() && IsWindowState(FLAG_VSYNC_HINT));
        assert(width == monitorWidth && height == monitorHeight);

        setWindowResolution(5);
        updatePresentation(false, false);
        updatePresentation(true, false);
        assert(IsWindowFullscreen() && width == monitorWidth && height == monitorHeight);

        setFullscreen(false);
        // A late window-manager decoration event can supersede the first resize.
        SetWindowSize(modeWidth, modeHeight);
        SetWindowPosition(0, 0);
        for (int frame = 0; frame < 3; ++frame) updatePresentation(false, false);
        assert(!IsWindowFullscreen() && width == 1600 && height == 900);
        assert(position.x == 85 && position.y == 40);
    }

    setFullscreen(true, true);
    assert(IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) && !IsWindowFullscreen());
    setFullscreen(false, true);
    assert(!IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) && width == 1600 && height == 900);

    std::puts("PASS: X11 native fullscreen, VSync changes and window restoration");
}
