#pragma once

// Player settings menu drawn over the game (not the developer debugger).
// Opens with Select pressed twice (F1 on a keyboard); L/R: tab, D-pad: item,
// Cross: change, Triangle: help, Circle: close. Settings apply at once and
// are saved to a small text file.

#include <atomic>

namespace hostmenu
{
    enum ScreenMode
    {
        kScreenFit = 0,     // keep the 4:3 picture, black bars
        kScreenStretch = 1, // fill the screen
        kScreenInteger = 2, // largest whole multiple (sharp pixels)
        kScreenWidescreen = 3, // the game's projection follows the drawable aspect
        kScreenModeCount,
    };

    inline constexpr float kOriginalAspect = 4.0f / 3.0f;
    inline constexpr float kWidescreenAspect = 16.0f / 9.0f;

    struct Settings
    {
        std::atomic<bool> exactAlpha{true}; // GPU renderer: alpha-fail pass
        std::atomic<bool> showFps{true};
        std::atomic<int> screenMode{kScreenFit};
        std::atomic<bool> widescreenActive{false}; // the game has applied its wide projection
        std::atomic<bool> fullscreen{false};
        std::atomic<int> volume{10};   // 0..10
        std::atomic<int> language{0};  // 0 auto, 1 Portuguese, 2 English
#if defined(_WIN32) || defined(__ANDROID__) || (defined(__linux__) && !defined(__ANDROID__))
        std::atomic<bool> vsync{true};
        std::atomic<int> windowResolution{0};
        std::atomic<bool> upscaleFsr{false};
        std::atomic<bool> frameGeneration{false};
#endif
        // Requested by the host, then acknowledged when the game updates its projection.
        std::atomic<float> widescreenTargetAspect{kWidescreenAspect};
        std::atomic<float> widescreenAppliedAspect{kWidescreenAspect};
    };

    Settings &settings();

    // Loads the saved settings (call once at startup).
    void load();
    // Writes them (and the renderer adjustments, native_tuning.h) now.
    void saveSettings();
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    // Called when the game's widescreen projection hook is installed.
    void enableWidescreen();
    enum class CampaignLanguage { Cancel, Original, PortugueseBrazil };
    // Invoked before booting an American disc with an installed translation.
    CampaignLanguage chooseCampaignLanguage(bool systemPortuguese);
#endif
    // Reads the controller and keyboard; call once per host frame.
    void update();
    // Draws the menu when open; call inside BeginDrawing/EndDrawing.
    void draw(int screenWidth, int screenHeight);
    bool isOpen();
    // True while the menu owns the controller (open, or a button pressed in
    // it is still held): the game sees no input then.
    bool inputBlocked();
    // The player chose "Return to launcher".
    bool quitRequested();
}
