#pragma once

#include "runtime/native_renderer.h"

#include <algorithm>
#include <cstdint>

namespace native_renderer::detail
{
    struct VulkanRecordedDraw
    {
        VulkanRecordedDraw(uint64_t id, const float *matrix, const DrawState &source, float nearPlane)
            : mesh(id), state(source), nearClip(nearPlane)
        {
            std::copy_n(matrix, 16, clip);
        }

        uint64_t mesh;
        float clip[16];
        DrawState state;
        float nearClip;
    };
}
