#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_camera.h"
#include "runtime/host_menu.h"
#include "runtime/ps2_stats.h"

#include <cstdlib>
#include <string_view>

namespace sotc_option_input
{
    struct Edition
    {
        uint32_t dispatch;
        uint32_t caller;
        uint32_t dispatchAdjust;
        uint32_t callerAdjust;
        uint32_t pad;
    };
    // The sprite menu update builds its event mask from controller buttons
    // before calling either the navigation or value-editing dispatcher. The pad address is MANAGER's
    // latched port-one iosPad state.
    inline constexpr Edition usa{0x0110F1D0u, 0x0110FD48u, 0x0110F688u, 0x0110FD60u, 0x0118D680u};
    inline constexpr Edition pal{0x0110B008u, 0x0110BB80u, 0x0110B4C0u, 0x0110BB98u, 0x011970E0u};

    constexpr uint32_t layerHash(std::string_view name)
    {
        // MakeStrHashValue scans the even characters, then the odd characters.
        uint32_t hash = 0;
        for (size_t parity = 0; parity < 2; ++parity)
            for (size_t index = parity; index < name.size(); index += 2)
                hash = 77u * hash + static_cast<uint32_t>(name[index] - '-');
        return hash;
    }

    inline uint32_t optionsLayer(const uint8_t *ram, uint32_t menu)
    {
        // SpriteMenuGetLayerNoByHash uses this same array and descriptor hash.
        if (!menu || menu > PS2_RAM_SIZE - 0xA4 || Ps2FastRead8(ram, menu + 8) != 0x21)
            return 0;
        const uint32_t layers = Ps2FastRead32(ram, menu + 0x94);
        const uint32_t count = Ps2FastRead32(ram, menu + 0x98);
        const uint32_t selected = Ps2FastRead32(ram, menu + 0x9C);
        constexpr uint32_t layerStride = 0x44;
        if (!layers || layers > PS2_RAM_SIZE || selected >= count ||
            count > (PS2_RAM_SIZE - layers) / layerStride)
            return 0;
        const uint32_t layer = layers + selected * layerStride;
        const uint32_t descriptor = Ps2FastRead32(ram, layer);
        if (!descriptor || descriptor > PS2_RAM_SIZE - 8)
            return 0;
        const uint32_t hash = Ps2FastRead32(ram, descriptor + 4);
        return hash == layerHash("OPTION_TOP") || hash == layerHash("SCR_POS_CURSOR") ? layer : 0;
    }

    struct DirectionRepeat
    {
        uint32_t layer = 0;
        int direction = 0;
        uint64_t lastSample = 0;
        uint64_t nextRepeat = 0;

        uint32_t update(uint32_t activeLayer, uint64_t vblank, int keys,
                        uint8_t leftX, uint8_t leftY, bool digital)
        {
            // Clear held input after replacing the menu or missing its update.
            if (activeLayer != layer || vblank < lastSample || vblank - lastSample > 5)
                direction = 0;
            layer = activeLayer;
            lastSample = vblank;

            const int x = static_cast<int>(leftX) - 128;
            const int y = static_cast<int>(leftY) - 128;
            const int threshold = direction == 0 ? 64 : 48;
            const int stick = std::abs(x) >= threshold && std::abs(x) >= std::abs(y) ?
                (x < 0 ? -1 : 1) : 0;
            const int requested = activeLayer && !digital ? (keys ? keys : stick) : 0;
            if (!requested || (requested == direction && vblank < nextRepeat))
            {
                direction = requested;
                return 0;
            }
            nextRepeat = vblank + (requested == direction ? 5 : 24);
            direction = requested;
            return requested < 0 ? 0x10u : 0x20u;
        }
    };

    template <const Edition &edition>
    inline DirectionRepeat horizontal;
    template <const Edition &edition, bool adjusting>
    inline PS2Runtime::RecompiledFunction original = nullptr;

    template <const Edition &edition, bool adjusting>
    void dispatch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (GPR_U32(ctx, 31) == (adjusting ? edition.callerAdjust : edition.caller))
        {
            const uint32_t menu = GPR_U32(ctx, 4);
            const uint32_t layer = optionsLayer(rdram, menu);
            if (layer != 0 && hostmenu::inputBlocked())
                horizontal<edition> = {};
            else if (layer != 0)
            {
                const uint32_t events = Ps2FastRead32(rdram, menu + 0xA0);
                // The game stores D-pad left/right as 0x80/0x20 in the high
                // byte of the pressed word. Its digital events retain priority.
                const bool digital = (Ps2FastRead32(rdram, edition.pad) & 0xA000u) || (events & 0x30u);
                const uint32_t event = horizontal<edition>.update(
                    layer, ps2_stats::vblanks.load(std::memory_order_relaxed),
                    desktop_input::boundCameraHorizontal(),
                    Ps2FastRead8(rdram, edition.pad + 0x54),
                    Ps2FastRead8(rdram, edition.pad + 0x55), digital);
                if (event != 0)
                    Ps2FastWrite32(rdram, menu + 0xA0, events | event);
            }
        }
        original<edition, adjusting>(rdram, ctx, runtime);
    }

    template <const Edition &edition, bool adjusting>
    void installDispatcher(PS2Runtime &runtime)
    {
        constexpr uint32_t address = adjusting ? edition.dispatchAdjust : edition.dispatch;
        if (!runtime.hasFunction(address))
            return;
        const auto dispatcher = runtime.lookupFunction(address);
        if (dispatcher == dispatch<edition, adjusting>)
            return;
        horizontal<edition> = {};
        original<edition, adjusting> = dispatcher;
        runtime.registerFunction(address, dispatch<edition, adjusting>);
    }

    template <const Edition &edition>
    void install(PS2Runtime &runtime)
    {
        installDispatcher<edition, false>(runtime);
        installDispatcher<edition, true>(runtime);
    }
}
