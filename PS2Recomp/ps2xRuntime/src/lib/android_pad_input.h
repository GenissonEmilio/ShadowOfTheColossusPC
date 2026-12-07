#pragma once

#include "runtime/ps2_android_runtime.h"

namespace ps2x::android::detail
{
    class PadInputLatch
    {
    public:
        void set(const PadInput &next)
        {
            // Touch events and guest pad reads run at different rates. Keep
            // edges until the guest samples them, even after a quick release.
            pending |= static_cast<uint16_t>(next.buttons & ~held.buttons);
            held = next;
        }

        PadInput consume()
        {
            PadInput sampled = held;
            sampled.buttons |= pending;
            pending = 0;
            return sampled;
        }

        void reset()
        {
            held = {};
            pending = 0;
        }

    private:
        PadInput held;
        uint16_t pending = 0;
    };
}
