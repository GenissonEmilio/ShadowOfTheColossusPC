// Exercise the presentation cadence without a window, Vulkan device or game.
#include "vulkan/vk_presenter.h"

#include <chrono>
#include <cstdio>

using native_renderer::vulkan::PresentPacer;

namespace
{
    PresentPacer::TimePoint at(int microseconds)
    {
        return PresentPacer::TimePoint(std::chrono::microseconds(microseconds));
    }

    bool expect(PresentPacer &pacer, int ready, int expected)
    {
        const auto deadline = pacer.deadline(at(ready));
        if (deadline == at(expected))
            return true;
        const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(deadline.time_since_epoch()).count();
        std::fprintf(stderr, "Deadline at %d us: expected %d us, got %lld us\n",
                     ready, expected, static_cast<long long>(micros));
        return false;
    }
}

int main()
{
    PresentPacer pacer;
    if (!expect(pacer, 100000, 107000) ||
        !expect(pacer, 118667, 123667) ||
        !expect(pacer, 138500, 140334) ||
        !expect(pacer, 157500, 157500) ||
        !expect(pacer, 160000, 167000) ||
        !expect(pacer, 195000, 202000))
        return 1;

    pacer.reset();
    if (!expect(pacer, 196000, 203000) || !expect(pacer, 192000, 199000))
        return 1;

    // At exactly two periods the default policy still starts with the lead.
    pacer.reset();
    if (!expect(pacer, 100000, 107000) || !expect(pacer, 133334, 140334))
        return 1;

    PresentPacer recovery(true);
    if (!expect(recovery, 100000, 107000) ||
        !expect(recovery, 133334, 133334) || // No old deadline after a stall.
        !expect(recovery, 146000, 150001) || // Anchor the next period at recovery.
        !expect(recovery, 190000, 190000) ||
        !expect(recovery, 191000, 198000) || // A burst still observes the lead cap.
        !expect(recovery, 180000, 187000))
        return 1;

    recovery.reset();
    if (!expect(recovery, 300000, 307000) || !expect(recovery, 318000, 323667))
        return 1;
    return 0;
}
