#pragma once

#include "../lan_coop.h"

#include <cstdint>

class PS2Runtime;

namespace sotc::lan::qa {

struct QuadratusSample {
    std::uint32_t actor = 0;
    std::uint32_t record = 0;
    std::uint32_t generation = 0;
    float hp = 0;
    float maxHp = 0;
    Phase phase = Phase::Idle;
    bool playable = false;
    std::uint32_t p1Hits = 0;
    std::uint32_t p2Hits = 0;
};

// Explicit opt-in from the SCUS-97472 QA installer. Call these on the EE thread.
bool installQuadratus(PS2Runtime& runtime, Role role = Role::Host);
QuadratusSample quadratus(const std::uint8_t* ram);
// Discard host-side observations when the guest timeline is restored.
void resetQuadratus();

} // namespace sotc::lan::qa
