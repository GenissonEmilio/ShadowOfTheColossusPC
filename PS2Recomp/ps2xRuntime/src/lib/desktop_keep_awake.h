#pragma once

// Keeps the computer and its screen awake while the game is open. Desktops
// count only keyboard and mouse as activity, so a player using a controller
// looks idle to them and the system suspends in the middle of the game.
namespace desktop_keep_awake
{
    void start();
    void stop();
}
