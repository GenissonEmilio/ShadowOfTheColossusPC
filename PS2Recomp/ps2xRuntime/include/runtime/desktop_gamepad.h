#ifndef PS2X_DESKTOP_GAMEPAD_H
#define PS2X_DESKTOP_GAMEPAD_H

#include <string_view>

namespace ps2pad
{
    // Linux exposes these Sony controller interfaces as separate evdev nodes.
    inline bool auxiliaryGamepadInterface(std::string_view name)
    {
        return name.ends_with(" Touchpad") || name.ends_with(" Motion Sensors");
    }
}

#endif
