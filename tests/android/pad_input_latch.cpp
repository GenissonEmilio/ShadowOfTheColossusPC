#include "android_pad_input.h"

#include <iostream>

int main()
{
    constexpr uint16_t cross = 1u << 14;
    constexpr uint16_t start = 1u << 3;
    constexpr uint16_t grip = 1u << 11;
    ps2x::android::detail::PadInputLatch pad;

    pad.set({cross});
    pad.set({});
    if (pad.consume().buttons != cross || pad.consume().buttons != 0)
    {
        std::cerr << "A short Cross tap must appear in exactly one pad read.\n";
        return 1;
    }

    pad.set({grip, .5f, 0, 0, -.5f});
    pad.set({static_cast<uint16_t>(grip | start), .5f, 0, 0, -.5f});
    pad.set({grip, .25f, 0, 0, -.25f});
    const auto sampled = pad.consume();
    if (sampled.buttons != (grip | start) || sampled.lx != .25f || sampled.ry != -.25f
        || pad.consume().buttons != grip || pad.consume().buttons != grip)
    {
        std::cerr << "Map, held grip, and the latest analog axes must survive together.\n";
        return 1;
    }
    pad.set({});
    if (pad.consume().buttons != 0)
    {
        std::cerr << "A held button already seen by the guest must stop on release.\n";
        return 1;
    }

    pad.set({cross});
    pad.set({grip, .5f, 0, 0, -.5f});
    pad.reset();
    const auto reset = pad.consume();
    if (reset.buttons || reset.lx || reset.ly || reset.rx || reset.ry)
    {
        std::cerr << "Reset must discard pending presses, held buttons, and analog axes.\n";
        return 1;
    }
    std::cout << "PASS: quick taps, holds, Map and analog input, and reset\n";
}
