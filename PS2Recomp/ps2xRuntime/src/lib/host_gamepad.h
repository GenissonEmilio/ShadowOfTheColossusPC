#pragma once

#include "runtime/ps2_pad.h"

namespace ps2pad
{
    // Host menus see every button, including chords reserved from the guest.
    GamepadState readHostGamepad();
}
