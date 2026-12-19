#pragma once

namespace desktop_input
{
    // The guest expects camera orbit, opposite to the desktop view direction.
    constexpr float cameraStickX(float viewX) { return -viewX; }

    struct MouseMotion {
        float x = 0.0f, y = 0.0f;
    };

    // Guest-side gameplay hooks read the same relative sample as the camera,
    // before the camera-specific horizontal sign change.
    MouseMotion mouseMotion();
    // Horizontal camera key bindings before mouse motion and camera transforms.
    int boundCameraHorizontal();
}
