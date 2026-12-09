#include "runtime/desktop_video.h"

#include <cassert>
#include <cstdio>

namespace
{
    int width = 1024, height = 720;
    Vector2 position{-1700, 80};
    int restoredWidth = 0, restoredHeight = 0;
    Vector2 restoredPosition{};
    unsigned int flags = 0;
    int transitions = 0;
}

bool IsWindowState(unsigned int mask) { return (flags & mask) != 0; }
bool IsWindowMaximized() { return IsWindowState(FLAG_WINDOW_MAXIMIZED); }
void ClearWindowState(unsigned int mask) { flags &= ~mask; }

int GetScreenWidth() { return width; }
int GetScreenHeight() { return height; }
int GetRenderWidth() { return width; }
int GetRenderHeight() { return height; }
Vector2 GetWindowPosition() { return position; }
double GetTime() { return 0.0; }
void TraceLog(int, const char *, ...) {}

void SetWindowSize(int w, int h)
{
    width = w;
    height = h;
}

void SetWindowPosition(int x, int y)
{
    position = {static_cast<float>(x), static_cast<float>(y)};
}

void MaximizeWindow()
{
    flags |= FLAG_WINDOW_MAXIMIZED;
    restoredWidth = width;
    restoredHeight = height;
    restoredPosition = position;
    SetWindowSize(1920, 1040);
    SetWindowPosition(-1920, 0);
}

void RestoreWindow()
{
    flags &= ~FLAG_WINDOW_MAXIMIZED;
    SetWindowSize(restoredWidth, restoredHeight);
    position = restoredPosition;
}

void ToggleBorderlessWindowed()
{
    ++transitions;
    if (!IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
    {
        assert(!IsWindowMaximized());
        flags |= FLAG_BORDERLESS_WINDOWED_MODE;
        flags |= FLAG_WINDOW_TOPMOST;
        SetWindowPosition(-1920, 0);
        SetWindowSize(1920, 1080);
    }
    else
    {
        flags &= ~(FLAG_BORDERLESS_WINDOWED_MODE | FLAG_WINDOW_TOPMOST);
        SetWindowPosition(0, 0);
        SetWindowSize(1024, 720);
    }
}

int main()
{
    using namespace desktop_video;

    setFullscreen(true);
    assert(IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE));
    assert(!IsWindowState(FLAG_WINDOW_TOPMOST));
    assert(width == 1920 && height == 1080 && position.x == -1920 && position.y == 0);

    setFullscreen(true);
    setWindowResolution(4);
    assert(transitions == 1 && width == 1920 && height == 1080);

    setFullscreen(false);
    assert(!IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE));
    assert(width == 1280 && height == 720 && position.x == -1700 && position.y == 80);

    MaximizeWindow();
    setFullscreen(true);
    setFullscreen(false);
    assert(IsWindowMaximized());
    assert(restoredWidth == 1280 && restoredHeight == 720);
    assert(restoredPosition.x == -1700 && restoredPosition.y == 80);

    setFullscreen(true);
    setWindowResolution(5);
    setFullscreen(false);
    assert(!IsWindowMaximized());
    assert(width == 1600 && height == 900 && position.x == -1700 && position.y == 80);
    std::puts("PASS: Windows borderless fullscreen, normal stacking and window restoration");
}
