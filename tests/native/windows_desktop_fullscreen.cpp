#include "runtime/desktop_video.h"

#define WIN32_LEAN_AND_MEAN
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
#include <GLFW/glfw3.h>

#include <cstdio>

namespace
{
    HWND testWindow = nullptr;

    LRESULT CALLBACK keepTestWindowUnfocused(int code, WPARAM parameter, LPARAM info)
    {
        if ((code == HCBT_ACTIVATE || code == HCBT_SETFOCUS) && reinterpret_cast<HWND>(parameter) == testWindow)
            return 1;
        return CallNextHookEx(nullptr, code, parameter, info);
    }

    bool check(bool condition, const char *message)
    {
        if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
        return condition;
    }

    bool displayModeUnchanged(const wchar_t *device, const DEVMODEW &expected)
    {
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        return EnumDisplaySettingsW(device, ENUM_CURRENT_SETTINGS, &current)
            && current.dmPelsWidth == expected.dmPelsWidth && current.dmPelsHeight == expected.dmPelsHeight
            && current.dmDisplayFrequency == expected.dmDisplayFrequency
            && current.dmBitsPerPel == expected.dmBitsPerPel && current.dmDisplayFlags == expected.dmDisplayFlags;
    }

    bool testFullscreen(HWND window)
    {
        GLFWwindow *context = glfwGetCurrentContext();
        if (!check(window && context && IsWindowHidden() && !IsWindowVisible(window), "hidden GLFW window"))
            return false;

        MONITORINFOEXW monitor{};
        monitor.cbSize = sizeof(monitor);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        RECT windowed{};
        if (!check(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)
                       && EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode)
                       && GetWindowRect(window, &windowed), "initial window geometry and display mode"))
            return false;

        desktop_video::setFullscreen(true);
        PollInputEvents();
        RECT borderless{};
        bool ok = check(IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) && glfwGetWindowMonitor(context) == nullptr,
                        "borderless fullscreen without a GLFW monitor attachment");
        ok &= check(!IsWindowVisible(window) && GetForegroundWindow() != window
                        && !(GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION)
                        && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
                    "hidden, undecorated and non-topmost fullscreen HWND");
        ok &= check(GetWindowRect(window, &borderless) && EqualRect(&borderless, &monitor.rcMonitor),
                    "fullscreen bounds match the monitor");
        ok &= check(displayModeUnchanged(monitor.szDevice, mode), "monitor mode preserved in fullscreen");

        desktop_video::setFullscreen(false);
        PollInputEvents();
        RECT restored{};
        ok &= check(!IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) && !IsWindowVisible(window)
                        && GetForegroundWindow() != window
                        && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION
                        && GetWindowRect(window, &restored) && EqualRect(&restored, &windowed),
                    "original hidden, decorated window geometry restored");
        ok &= check(displayModeUnchanged(monitor.szDevice, mode), "monitor mode preserved after restoration");
        if (ok)
            std::printf("PASS: hidden Windows borderless fullscreen at %lux%lu %lu Hz and geometry restored\n",
                        mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency);
        return ok;
    }
}

int main()
{
    SetConfigFlags(FLAG_WINDOW_HIDDEN | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_UNFOCUSED);
    InitWindow(640, 480, "SotC borderless fullscreen test");
    if (!check(IsWindowReady(), "raylib initialized")) return 1;

    // raylib requests focus when toggling borderless mode. Veto activation
    // and focus for this hidden window, on this thread only.
    testWindow = static_cast<HWND>(GetWindowHandle());
    const HHOOK hook = SetWindowsHookExW(WH_CBT, keepTestWindowUnfocused, nullptr, GetCurrentThreadId());
    const bool ok = check(hook != nullptr, "activation guard installed") && testFullscreen(testWindow);
    CloseWindow();
    const bool removed = hook && check(UnhookWindowsHookEx(hook), "activation guard removed");
    return ok && removed ? 0 : 1;
}
