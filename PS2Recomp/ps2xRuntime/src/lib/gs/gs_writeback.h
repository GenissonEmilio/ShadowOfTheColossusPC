#pragma once

#include "runtime/gs/ps2_gs_memory.h"

namespace GSMem
{
    // Writes full-width RGBA8 rows at the top of a single color page.
    // Returns false for other formats. The caller holds the VRAM lock and tracks writes.
    bool WriteColorPageRgba8(u8* data, u32 psm, u32 page, const u8* pixels, usz pitch, u32 rows);
}
