// Built with the pinned GLFW source, which owns the Windows user index and
// evdev file descriptor for each joystick slot.
#include "internal.h"
#include <stdbool.h>
#include <stdint.h>

#if defined(_GLFW_WIN32)

// GLFW supplies its own XInput declarations and does not include XInput.h.
typedef struct { WORD left, right; } XInputMotors;
typedef DWORD (WINAPI *SetVibration)(DWORD, XInputMotors *);
static DWORD activeIndex = XUSER_MAX_COUNT;

static bool setVibration(DWORD index, uint16_t strong, uint16_t weak)
{
    if (!_glfw.win32.xinput.instance)
        return false;
    const SetVibration setState = (SetVibration) GetProcAddress(_glfw.win32.xinput.instance, "XInputSetState");
    XInputMotors motors = {strong, weak};
    return setState && setState(index, &motors) == ERROR_SUCCESS;
}

GLFWAPI void ps2GlfwStopRumble(void)
{
    if (activeIndex < XUSER_MAX_COUNT && _glfw.initialized)
        setVibration(activeIndex, 0, 0);
    activeIndex = XUSER_MAX_COUNT;
}

GLFWAPI bool ps2GlfwPlayRumble(int joystick, uint16_t strong, uint16_t weak)
{
    const _GLFWjoystick *js = &_glfw.joysticks[joystick];
    if (!js->connected || js->win32.device)
    {
        ps2GlfwStopRumble();
        return false;
    }
    if (js->win32.index != activeIndex)
        ps2GlfwStopRumble();
    if (!setVibration(js->win32.index, strong, weak))
        return false;
    activeIndex = js->win32.index;
    return true;
}

#elif defined(GLFW_BUILD_LINUX_JOYSTICK)

#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int rumbleFd = -1;
static struct ff_effect effect;

GLFWAPI void ps2GlfwStopRumble(void)
{
    if (rumbleFd < 0)
        return;

    // Closing the evdev descriptor removes its effect and stops playback.
    close(rumbleFd);
    rumbleFd = -1;
}

static bool matchesInputDescriptor(int inputFd)
{
    struct stat input;
    struct stat output;
    return fstat(inputFd, &input) == 0 && fstat(rumbleFd, &output) == 0 &&
           input.st_dev == output.st_dev && input.st_ino == output.st_ino;
}

GLFWAPI bool ps2GlfwPlayRumble(int joystick, uint16_t strong, uint16_t weak)
{
    const _GLFWjoystick *js = &_glfw.joysticks[joystick];
    if (!js->connected)
    {
        ps2GlfwStopRumble();
        return false;
    }
    if (rumbleFd >= 0 && !matchesInputDescriptor(js->linjs.fd))
    {
        ps2GlfwStopRumble();
        return false;
    }

    if (rumbleFd < 0)
    {
        // Reopen GLFW's read descriptor for output, even if the event node
        // has been reused or more than one controller has the same name.
        char path[48];
        snprintf(path, sizeof(path), "/proc/self/fd/%d", js->linjs.fd);
        rumbleFd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (rumbleFd < 0)
            return false;
        effect = (struct ff_effect) {.type = FF_RUMBLE, .id = -1, .replay.length = 300};
    }

    if (effect.id < 0 || effect.u.rumble.strong_magnitude != strong || effect.u.rumble.weak_magnitude != weak)
    {
        effect.u.rumble.strong_magnitude = strong;
        effect.u.rumble.weak_magnitude = weak;
        if (ioctl(rumbleFd, EVIOCSFF, &effect) < 0)
        {
            ps2GlfwStopRumble();
            return false;
        }
    }

    const struct input_event play = {.type = EV_FF, .code = effect.id, .value = 1};
    if (write(rumbleFd, &play, sizeof(play)) != sizeof(play))
    {
        ps2GlfwStopRumble();
        return false;
    }
    return true;
}

#else

GLFWAPI void ps2GlfwStopRumble(void) {}
GLFWAPI bool ps2GlfwPlayRumble(int joystick, uint16_t strong, uint16_t weak)
{
    (void) joystick;
    (void) strong;
    (void) weak;
    return false;
}

#endif
