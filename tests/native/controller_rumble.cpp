// ROM-free check of the USA and PAL guest motor call sites.
#include "../../game/overrides/sotc_rumble.h"
#include <stdexcept>

static unsigned originalCalls;
static unsigned hostCommands;
static bool smallMotor;
static uint8_t largeMotor;

void ps2pad::setRumble(bool small, uint8_t large)
{
    ++hostCommands;
    smallMotor = small;
    largeMotor = large;
}

static void require(bool passed, const char *message)
{
    if (!passed)
        throw std::runtime_error(message);
}

template <const sotc_rumble::Region &region>
static void check()
{
    sotc_rumble::original<region> = [](uint8_t *, R5900Context *, PS2Runtime *) { ++originalCalls; };
    uint8_t memory[16] = {0, 0, 0x03, 173};
    R5900Context ctx{};
    ctx.pc = region.sendActuators;
    SET_GPR_U32(&ctx, 5, 2);
    SET_GPR_U32(&ctx, 31, region.padTickReturn);
    auto call = [&] { sotc_rumble::sendActuators<region>(memory, &ctx, nullptr); };
    const auto sent = hostCommands;
    const auto entered = originalCalls;
    call();
    require(hostCommands == sent + 1 && smallMotor && largeMotor == 173, "Motor bytes were misread.");
    SET_GPR_U32(&ctx, 19, 1);
    call();
    SET_GPR_U32(&ctx, 19, 0);
    SET_GPR_U32(&ctx, 31, 0);
    call();
    SET_GPR_U32(&ctx, 31, region.padTickReturn);
    ctx.pc += 4;
    call();
    require(hostCommands == sent + 1, "An unrelated pad command reached the host.");
    ctx.pc = region.sendActuators;
    memory[2] = 0x02;
    memory[3] = 0;
    call();
    require(hostCommands == sent + 2 && !smallMotor && largeMotor == 0, "The stop command was lost.");
    require(originalCalls == entered + 5, "A command skipped the original guest routine.");
}

int main()
{
    check<sotc_rumble::usa>();
    check<sotc_rumble::pal>();
}
