#pragma once

namespace native_renderer::detail
{
    template <typename Slots, typename IsReusable>
    constexpr int readySharedSpare(const Slots &slots, int latest, int preferred,
                                   int width, int height, IsReusable isReusable)
    {
        int spare = -1;
        for (int i = 0; i < static_cast<int>(slots.size()); ++i)
        {
            const auto &slot = slots[i];
            if (i == preferred || i == latest || slot.leased || !isReusable(slot.sampled))
                continue;
            spare = i;
            if (slot.target.width == width && slot.target.height == height)
                break;
        }
        return spare;
    }
}
