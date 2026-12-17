#pragma once

class PS2Runtime;

namespace sotc::lan::qa {

// USA QA only. Install after the normal gamecore overrides. The harness
// uses fresh card and state directories when SOTC_QA_QUADRATUS_ROUTE=1.
bool installRoute(PS2Runtime& runtime);

} // namespace sotc::lan::qa
