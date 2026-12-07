#pragma once

#include <string_view>

namespace ps2x::achievements
{
    void start();
    void stop();
    void unlock(std::string_view id, bool casual = false);
    void markCasual(std::string_view reason);
    void draw(bool menuOpen);
#if defined(__ANDROID__)
    const char *androidToast();
#endif
}
