#pragma once

namespace desktop_input
{
    // The guest expects camera orbit, opposite to the desktop view direction.
    constexpr float cameraStickX(float viewX) { return -viewX; }
}
