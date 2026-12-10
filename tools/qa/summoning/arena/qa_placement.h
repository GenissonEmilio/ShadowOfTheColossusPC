#pragma once

#include <array>
#include <atomic>
#include <cstdlib>

namespace bacia_qa
{
inline constexpr std::array<float, 3> previewOrigin{-296.f, 0.10f, -246.f};
inline constexpr std::array<float, 3> walkTestOrigin{-296.f, 0.75f, -246.f};

// Keep the stage's streaming coordinates while placing the arena above the
// campaign terrain and outside the actors' local collision query range.
inline const std::array<float, 3> &independentArenaOrigin()
{
    static constexpr std::array<float, 3> shrinePreview{-296.f, 120.f, -246.f};
    static constexpr std::array<float, 3> knightArea{298.f, 120.f, -1402.f};
    static const bool nativeField = std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD");
    return nativeField ? knightArea : shrinePreview;
}
inline constexpr std::array<float, 3> playerStart{-6.f, 0.f, 16.f};
inline constexpr std::array<float, 3> colossusStart{5.f, 0.f, -14.f};
inline constexpr std::array<float, 4> playerRotation{0.f, 0.f, 0.f, 1.f};
inline constexpr std::array<float, 4> colossusRotation{0.f, 1.f, 0.f, 0.f};
inline std::atomic<bool> independentArenaActive{false};

inline bool isolatedProfile()
{
    const char *cards = std::getenv("PS2X_MEMCARD_DIR");
    const char *states = std::getenv("PS2X_STATE_DIR");
    return cards && *cards && states && *states &&
           (std::getenv("PS2X_HIDDEN_WINDOW") || std::getenv("SOTC_QA_ARENA_TITLE_CHILD"));
}

inline bool independentArenaRequested()
{
    static const bool enabled = std::getenv("SOTC_QA_BACIA_ARENA") &&
                                std::getenv("SOTC_QA_BACIA_COLLISION") &&
                                std::getenv("SOTC_QA_BACIA_MESH") &&
                                isolatedProfile();
    return enabled;
}
}
