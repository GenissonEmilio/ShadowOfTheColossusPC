#include "MiniTest.h"
#include "Kernel/Syscalls/System.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace
{
    constexpr uint32_t kGuestEntry = 0x300000u;
    constexpr uint32_t kSampleCycles = 1024u;
    std::array<uint64_t, 3> fieldCycles;

    void sampleVideoFields(uint8_t *, R5900Context *, PS2Runtime *runtime)
    {
        auto &scheduler = runtime->eeScheduler();
        const uint64_t tick = scheduler.currentVSyncTick();
        if (tick > 0 && tick <= fieldCycles.size() && fieldCycles[tick - 1] == 0)
            fieldCycles[tick - 1] = scheduler.eeCycle();
        if (tick >= fieldCycles.size())
            runtime->requestStop();
        else
            scheduler.accountCycles(kSampleCycles);
    }

    // A game whose frames take longer than a VBlank: the interrupt wakes a
    // counter thread through a one-slot queue, and that one wakes the game.
    constexpr uint32_t kGameStart = 0x300100u;
    constexpr uint32_t kGameWait = 0x300110u;
    constexpr uint32_t kGameFrame = 0x300120u;
    constexpr uint32_t kCounterWait = 0x300130u;
    constexpr uint32_t kCounterTick = 0x300140u;
    constexpr uint32_t kVBlankHandler = 0x300150u;
    constexpr int kLateFrames = 20;
    int vblankSemaphore = 0, gameSemaphore = 0, gameFrames = 0;
    uint64_t countedVBlanks = 0u, deliveredVBlanks = 0u;
    bool vblankQueued = false;

    void gameStart(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        auto &scheduler = runtime->eeScheduler();
        vblankSemaphore = scheduler.createSemaphore(0, 1, 0u, 0u);
        gameSemaphore = scheduler.createSemaphore(0, 1, 0u, 0u);
        scheduler.addIrqHandler(false, 2u, kVBlankHandler, true, 0u, 0u, 0u);
        EeThreadCreateParams counter{};
        counter.entry = kCounterWait;
        counter.stack = 0x1C000u;
        counter.stackSize = 0x1000u;
        counter.priority = 10;
        const int id = scheduler.createThread(counter);
        scheduler.startThread(id, 0u, *context, false);
        int previous = 0;
        scheduler.changePriority(1, 40, false, previous);
        scheduler.enableHostClockSync();
        context->pc = kGameWait;
    }

    void gameWait(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        // Each frame waits for a VBlank that has not happened yet.
        (void)runtime->eeScheduler().pollSemaphore(gameSemaphore);
        context->pc = kGameFrame;
        runtime->eeScheduler().waitSemaphore(gameSemaphore);
    }

    void gameFrame(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        context->pc = kGameWait;
        if (++gameFrames == kLateFrames)
        {
            deliveredVBlanks = runtime->eeScheduler().currentVSyncTick();
            runtime->requestStop();
        }
    }

    void counterWait(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        context->pc = kCounterTick;
        runtime->eeScheduler().waitSemaphore(vblankSemaphore);
    }

    void counterTick(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        vblankQueued = false;
        ++countedVBlanks;
        context->pc = kCounterWait;
        runtime->eeScheduler().accountCycles(kSampleCycles);
        runtime->eeScheduler().signalSemaphore(gameSemaphore, false);
    }

    void vblankHandler(uint8_t *, R5900Context *context, PS2Runtime *runtime)
    {
        context->pc = 0u;
        if (vblankQueued)
            return; // a full queue drops the message, as the game's does
        vblankQueued = true;
        runtime->eeScheduler().signalSemaphore(vblankSemaphore, true);
    }

    // Two guest threads that hand each other a semaphore through libkernel
    // wrappers (`li v1; syscall; jr ra; nop`), called the way generated code
    // calls them: callGuest, and on to the caller when that says false.
    constexpr uint32_t kPingEntry = 0x300200u, kPingBack = 0x300208u;
    constexpr uint32_t kPongEntry = 0x300210u, kPongBack = 0x300218u;
    constexpr uint32_t kSignalSema = 0x300220u, kWaitSema = 0x300230u;
    constexpr uint32_t kSignalMidway = 0x300250u;
    constexpr uint32_t kJrRa = 0x03E00008u;
    constexpr int kHandoffs = 100;
    int pingSemaphore = 0, pongSemaphore = 0;
    std::vector<int> handoffs;
    int hostExceptions = 0, wrongResults = 0, codeAfterSyscall = 0;

    template <uint32_t Address, uint32_t Syscall>
    void libkernelWrapper(uint8_t *ram, R5900Context *context, PS2Runtime *runtime)
    {
        if (context->pc == Address)
        {
            context->pc = Address + 8u;
            try
            {
                runtime->handleSyscall(ram, context, Syscall);
            }
            catch (const EeDispatcherTransfer &)
            {
                ++hostExceptions;
                throw;
            }
            if (runtime->m_eeClock.unwinding)
                return;
        }
        if (Address == kSignalMidway)
            ++codeAfterSyscall;
        context->pc = GPR_U32(context, 31);
    }

    bool call(uint8_t *ram, R5900Context *context, PS2Runtime *runtime, uint32_t target, int argument, uint32_t ra)
    {
        SET_GPR_S32(context, 4, argument);
        SET_GPR_U32(context, 31, ra);
        context->pc = target;
        return runtime->callGuest(ram, context, target, ra, ra - 8u, PS2Runtime::GuestBranchKind::DirectCall, "JAL");
    }

    // Signal the other side, then wait for this one. `Midway` signals through
    // a syscall with guest code still after it, which must run once, when the
    // thread goes on.
    // By name: the call generated code makes for a libkernel import.
    enum class Shape { Wrapper, Midway, ByName };
    bool callByName(uint8_t *ram, R5900Context *context, PS2Runtime *runtime,
                    void (*syscall)(uint8_t *, R5900Context *, PS2Runtime *), int argument, uint32_t ra)
    {
        SET_GPR_S32(context, 4, argument);
        SET_GPR_U32(context, 31, ra);
        context->pc = ra;
        try
        {
            syscall(ram, context, runtime);
        }
        catch (const EeDispatcherTransfer &)
        {
            ++hostExceptions;
            throw;
        }
        return context->pc == ra && !runtime->m_eeClock.unwinding;
    }

    template <uint32_t Entry, uint32_t Back, Shape How>
    void player(uint8_t *ram, R5900Context *context, PS2Runtime *runtime)
    {
        const bool ping = Entry == kPingEntry;
        const int mine = ping ? pingSemaphore : pongSemaphore, other = ping ? pongSemaphore : pingSemaphore;
        for (;;)
        {
            if (context->pc == Entry)
            {
                if (GPR_S32(context, 16) != 0 && GPR_S32(context, 2) != mine)
                    ++wrongResults; // v0 of the WaitSema that ended
                SET_GPR_S32(context, 16, 1);
                handoffs.push_back(ping ? 0 : 1);
                if (static_cast<int>(handoffs.size()) >= kHandoffs)
                {
                    runtime->requestStop();
                    return;
                }
                if (!(How == Shape::ByName
                          ? callByName(ram, context, runtime, ps2_syscalls::SignalSema, other, Back)
                          : call(ram, context, runtime, How == Shape::Midway ? kSignalMidway : kSignalSema, other, Back)))
                    return;
            }
            if (GPR_S32(context, 2) != other)
                ++wrongResults; // v0 of the SignalSema
            if (!(How == Shape::ByName ? callByName(ram, context, runtime, ps2_syscalls::WaitSema, mine, Entry)
                                       : call(ram, context, runtime, kWaitSema, mine, Entry)))
                return;
        }
    }
}

void register_pal_video_timing_tests()
{
    MiniTest::Case("EEVideoTiming", [](TestCase &suite)
    {
        suite.Run("European CRT mode selects the field cadence", [](TestCase &test)
        {
            const auto previousPaths = PS2Runtime::getIoPaths();
            struct Mode
            {
                const char *boot;
                uint32_t setting;
                uint64_t fieldMicroseconds;
            };
            const std::array modes{
                Mode{"SCES_533.26", 0x03u, 20000u},
                Mode{"SCES_533.26", 0x02u, 16667u},
                Mode{"SCUS_974.72", 0x03u, 16667u},
            };
            for (const auto &mode : modes)
            {
                std::vector<uint8_t> ram(PS2_RAM_SIZE);
                auto runtime = std::make_unique<PS2Runtime>();
                PS2Runtime::IoPaths paths;
                paths.elfPath = mode.boot;
                PS2Runtime::setIoPaths(paths);
                R5900Context context;
                context.pc = kGuestEntry;
                runtime->eeScheduler().reset(ram.data(), context);
                // The European menu can switch from its initial PAL mode to NTSC.
                SET_GPR_U32(&context, 5, 0x03u);
                ps2_syscalls::SetGsCrt(ram.data(), &context, runtime.get());
                SET_GPR_U32(&context, 5, mode.setting);
                ps2_syscalls::SetGsCrt(ram.data(), &context, runtime.get());
                runtime->registerFunction(kGuestEntry, sampleVideoFields);
                fieldCycles.fill(0);
                runtime->eeScheduler().run();

                const uint64_t expected = (mode.fieldMicroseconds * EeScheduler::kEeClockHz + 999999u) / 1000000u;
                const uint64_t measured = fieldCycles[2] - fieldCycles[1];
                test.IsTrue(measured + 2u * kSampleCycles >= expected && measured <= expected + 2u * kSampleCycles,
                            std::string(mode.boot) + " field cadence at mode " + std::to_string(mode.setting));
            }
            PS2Runtime::setIoPaths(previousPaths);
        });

        suite.Run("A late game thread does not lose VBlank interrupts", [](TestCase &test)
        {
            std::vector<uint8_t> ram(PS2_RAM_SIZE);
            auto runtime = std::make_unique<PS2Runtime>();
            runtime->registerFunction(kGameStart, gameStart);
            runtime->registerFunction(kGameWait, gameWait);
            runtime->registerFunction(kGameFrame, gameFrame);
            runtime->registerFunction(kCounterWait, counterWait);
            runtime->registerFunction(kCounterTick, counterTick);
            runtime->registerFunction(kVBlankHandler, vblankHandler);
            gameFrames = 0;
            vblankQueued = false;
            countedVBlanks = deliveredVBlanks = 0u;
            R5900Context context;
            context.pc = kGameStart;
            runtime->eeScheduler().reset(ram.data(), context);
            runtime->eeScheduler().run();

            test.IsTrue(countedVBlanks + 1u >= deliveredVBlanks,
                        "counted " + std::to_string(countedVBlanks) + " of " + std::to_string(deliveredVBlanks) + " VBlanks");
            // 25 ms frames span 1.5 VBlanks: one VBlank per frame would mean
            // the game runs in slow motion instead of catching up.
            test.IsTrue(deliveredVBlanks > static_cast<uint64_t>(kLateFrames) * 5u / 4u,
                        "time keeps up: " + std::to_string(deliveredVBlanks) + " VBlanks in " + std::to_string(kLateFrames) + " late frames");
        });

        suite.Run("Guest threads switch at a syscall without a host exception", [](TestCase &test)
        {
            for (const Shape shape : {Shape::Wrapper, Shape::Midway, Shape::ByName})
            {
                std::vector<uint8_t> ram(PS2_RAM_SIZE);
                auto runtime = std::make_unique<PS2Runtime>();
                const uint32_t returns[2] = {kJrRa, 0u};
                for (const uint32_t wrapper : {kSignalSema, kWaitSema})
                    std::memcpy(ram.data() + wrapper + 8u, returns, sizeof(returns));
                R5900Context context;
                context.pc = kPingEntry;
                auto &scheduler = runtime->eeScheduler();
                scheduler.reset(ram.data(), context);
                pingSemaphore = scheduler.createSemaphore(0, 2, 0u, 0u);
                pongSemaphore = scheduler.createSemaphore(0, 2, 0u, 0u);
                const auto ping = shape == Shape::Midway ? player<kPingEntry, kPingBack, Shape::Midway>
                                : shape == Shape::ByName ? player<kPingEntry, kPingBack, Shape::ByName>
                                                         : player<kPingEntry, kPingBack, Shape::Wrapper>;
                const auto pong = shape == Shape::Midway ? player<kPongEntry, kPongBack, Shape::Midway>
                                : shape == Shape::ByName ? player<kPongEntry, kPongBack, Shape::ByName>
                                                         : player<kPongEntry, kPongBack, Shape::Wrapper>;
                runtime->registerFunction(kPingEntry, ping);
                runtime->registerFunction(kPingBack, ping);
                runtime->registerFunction(kPongEntry, pong);
                runtime->registerFunction(kPongBack, pong);
                runtime->registerFunction(kSignalSema, libkernelWrapper<kSignalSema, 0x42u>);
                runtime->registerFunction(kSignalSema + 8u, libkernelWrapper<kSignalSema, 0x42u>);
                runtime->registerFunction(kWaitSema, libkernelWrapper<kWaitSema, 0x44u>);
                runtime->registerFunction(kWaitSema + 8u, libkernelWrapper<kWaitSema, 0x44u>);
                runtime->registerFunction(kSignalMidway, libkernelWrapper<kSignalMidway, 0x42u>);
                runtime->registerFunction(kSignalMidway + 8u, libkernelWrapper<kSignalMidway, 0x42u>);
                EeThreadCreateParams other{};
                other.entry = kPongEntry;
                other.stack = 0x1C000u;
                other.stackSize = 0x1000u;
                other.priority = 10; // above the main thread: preempts it in SignalSema
                handoffs.clear();
                hostExceptions = wrongResults = codeAfterSyscall = 0;
                int previous = 0;
                scheduler.changePriority(1, 40, false, previous);
                const int id = scheduler.createThread(other);
                scheduler.startThread(id, 0u, context, false);
                scheduler.run();
                bool alternates = static_cast<int>(handoffs.size()) == kHandoffs;
                for (size_t i = 1; i < handoffs.size(); ++i)
                    alternates = alternates && handoffs[i] != handoffs[i - 1];
                test.IsTrue(alternates, "the two threads should take turns");
                test.Equals(wrongResults, 0, "each syscall should return its own result after the switch");
                test.Equals(hostExceptions, 0, "no switch at a syscall should throw");
                if (shape == Shape::Midway) // each signal but one still on its way at the stop
                    test.IsTrue(codeAfterSyscall >= kHandoffs - 2 && codeAfterSyscall <= kHandoffs,
                                "the code after a syscall should run once: " + std::to_string(codeAfterSyscall));
            }
        });
    });
}
