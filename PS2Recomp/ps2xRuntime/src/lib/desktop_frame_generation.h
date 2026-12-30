#pragma once

#include "raylib.h"

namespace desktop_video
{
    // The picture `phase` (0..1) of the way from one real frame to the next.
    // The motion between them is searched once, on the first call for a pair.
    // Not in runtime/desktop_video.h: the recompiled game would be compiled again.
    Texture2D interpolate(Texture2D previous, Texture2D current, float phase, bool newPair);
}
