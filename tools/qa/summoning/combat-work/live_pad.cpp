#include "runtime/ps2_pad.h"
#include "runtime/ps2_stats.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

extern "C" bool __real__ZN12PSPadBackend9readStateEiiPhm(
    PSPadBackend *, int, int, uint8_t *, size_t);

extern "C" bool __wrap__ZN12PSPadBackend9readStateEiiPhm(
    PSPadBackend *backend, int port, int slot, uint8_t *data, size_t size)
{
    if (!__real__ZN12PSPadBackend9readStateEiiPhm(backend, port, slot, data, size))
        return false;
    static const char *path = std::getenv("SOTC_QA_LIVE_PAD");
    if (!path || port != 0 || slot != 0)
        return true;

    struct Command {
        unsigned long long sequence = 0;
        unsigned buttons = 0;
        float lx = 0, ly = 0, rx = 0, ry = 0;
    };
    static Command live;
    static uint64_t polled = std::numeric_limits<uint64_t>::max();
    static uint64_t expires = 0;
    const auto now = ps2_stats::vblanks.load(std::memory_order_relaxed);
    if (now != polled && now % 2 == 0)
    {
        polled = now;
        if (std::FILE *file = std::fopen(path, "r"))
        {
            Command next;
            unsigned duration = 0;
            const int fields = std::fscanf(file, "%llu %u %f %f %f %f %x",
                                           &next.sequence, &duration,
                                           &next.lx, &next.ly, &next.rx, &next.ry, &next.buttons);
            std::fclose(file);
            if (fields == 7 && next.sequence > live.sequence && duration <= 600u && next.buttons <= 0xffffu &&
                std::isfinite(next.lx) && std::isfinite(next.ly) &&
                std::isfinite(next.rx) && std::isfinite(next.ry))
            {
                live = next;
                expires = now + duration;
                std::fprintf(stderr, "[qa-pad] sequence=%llu start=%llu expires=%llu mask=%04x\n",
                             live.sequence, static_cast<unsigned long long>(now),
                             static_cast<unsigned long long>(expires), live.buttons);
            }
        }
    }
    if (now < expires)
    {
        const auto axis = [](float value) {
            return static_cast<uint8_t>(std::lround((1.0f + std::clamp(value, -1.0f, 1.0f)) * 127.5f));
        };
        const auto released = static_cast<uint16_t>(~live.buttons);
        data[2] = static_cast<uint8_t>(released);
        data[3] = static_cast<uint8_t>(released >> 8);
        data[4] = axis(live.rx);
        data[5] = axis(live.ry);
        data[6] = axis(live.lx);
        data[7] = axis(live.ly);
    }
    return true;
}
