#include "MiniTest.h"
#include "Kernel/Syscalls/System.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <array>
#include <chrono>
#include <memory>
#include <thread>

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
    });
}
