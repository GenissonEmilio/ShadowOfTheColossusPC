#pragma once
// Text, surfaces and icons of the settings menu and the status text, in the
// look of the Android launcher. raylib's own font is a small bitmap and its
// rounded shapes have no anti-aliasing. Window thread only.

#include "raylib.h"

namespace ui
{
    inline constexpr Color kGold{221, 191, 131, 255}, kCream{245, 234, 218, 255}, kMuted{193, 180, 160, 255},
        kDisabled{126, 113, 95, 255}, kDivider{85, 70, 51, 255}, kOnGold{34, 25, 15, 255};

    enum class Face { Regular, Medium, Serif };
    enum class Icon
    {
        Quality, Effects, Display, States, System, Debug, Sigil, Check, Previous, Next, PadCross, PadCircle, PadTriangle
    };

    // `size` is the em size in pixels. The capitals are centred between y and y + size.
    int measure(Face face, const char *text, int size);
    void text(Face face, const char *text, int x, int y, int size, Color color);
    void icon(Icon icon, float x, float y, float size, Color color);
    // A rounded rectangle filled from top to bottom, with a border of `line` pixels.
    void surface(Rectangle area, float radius, Color top, Color bottom, Color border, float line);
}
