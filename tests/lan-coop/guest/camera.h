#pragma once

class PS2Runtime;

namespace sotc::lan::qa {
// USA only. Install after GameCore and the normal overrides for SOTC_LAN_CAMERA=p1|p2.
bool installCamera(PS2Runtime& runtime);
}
