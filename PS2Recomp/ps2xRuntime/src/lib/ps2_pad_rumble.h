#pragma once

#include <cstdint>

namespace ps2pad
{
    // The guest thread publishes a motor command for the selected controller.
    void setRumble(bool small, uint8_t large);
    // The window thread updates and releases the host effect.
    void pollRumble(bool focused);
    void stopRumble();
}
