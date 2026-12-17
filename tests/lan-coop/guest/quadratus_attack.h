#pragma once

#include <cstdint>

class PS2Runtime;

namespace sotc::lan::qa {

struct QuadratusFighter {
    std::uint32_t actor = 0;
    std::uint32_t work = 0;
    std::int32_t equipped = -1;
    std::int32_t requestedWeapon = -1;
    std::uint32_t parent = 0;
    bool aiming = false;
};

// EE thread only. Parent reports a native geometry attachment, which can
// represent standing on a part as well as holding it.
QuadratusFighter quadratusFighter(const std::uint8_t* ram, std::uint32_t actor);
bool installQuadratusAttack(PS2Runtime& runtime);

} // namespace sotc::lan::qa
