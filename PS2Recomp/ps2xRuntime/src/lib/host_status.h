#pragma once
// The frame counter and short messages drawn over the game, where the player
// put them (settings menu, "FPS position"). Not in runtime/host_menu.h: the
// recompiled game includes that one and would have to be compiled again.

#include <string>

namespace hostmenu
{
    // Call inside BeginDrawing/EndDrawing. `frames` is "30" or "30 + 30"; empty texts are not drawn.
    void drawStatus(const std::string &frames, const std::string &message, int screenWidth, int screenHeight);
}
