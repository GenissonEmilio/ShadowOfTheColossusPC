#pragma once
#include <cstdint>

class PS2Runtime;

namespace sotc::lan::qa {
// USA QA only. Install after gamecore and the normal overrides, on the game thread.
// SOTC_LAN_WANDER=trace observes the loader. 1 enables the second actor and bot.
bool installWander(PS2Runtime& runtime);
using WanderCamera = std::uint32_t (*)(const std::uint8_t*);
void setWanderCamera(WanderCamera camera);
struct QuadratusSample;
using WanderEncounter = QuadratusSample (*)(const std::uint8_t*);
void setWanderEncounter(WanderEncounter encounter);
std::uint32_t firstWander(const std::uint8_t* ram);
std::uint32_t secondWander(const std::uint8_t* ram);
} // namespace sotc::lan::qa
