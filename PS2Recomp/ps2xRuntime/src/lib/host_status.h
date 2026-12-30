#pragma once
// The frame counter and short messages drawn over the game, where the player
// put them (settings menu, "FPS position"). Not in runtime/host_menu.h: the
// recompiled game includes that one and would have to be compiled again.

#include <string>

namespace hostmenu
{
    // Call inside BeginDrawing/EndDrawing. `frames` is "30" or "30 + 30"; empty texts are not drawn.
    void drawStatus(const std::string &frames, const std::string &message, int screenWidth, int screenHeight);

    // Frame generation: pictures shown for each one the game draws. 1: off.
    inline constexpr int kMostGeneration = 4;
    int frameGenerationFactor();
    // Takes a saved value: 0 off, 1 (saved up to v1.2.45) and 2: 2x, 3: 3x, 4: 4x.
    void setFrameGeneration(int value);
}
