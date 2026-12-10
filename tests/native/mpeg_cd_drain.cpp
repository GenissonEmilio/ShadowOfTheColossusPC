#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/host_state.h"
#include "Stubs/CD.h"
#include "Stubs/MPEG.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
    constexpr uint32_t kSector = 2048;
    constexpr uint32_t kMpeg = 0x00120000;
    constexpr uint32_t kGuestFileInfo = 0x00121000;
    constexpr uint32_t kGuestPath = 0x00121100;
    constexpr uint32_t kGuestError = 0x00121200;
    constexpr uint32_t kCallback = 0x00122000;
    constexpr uint32_t kIdle = 0x00122100;
    constexpr uint32_t kRing = 0x00123000;
    constexpr uint8_t kFirst = 0x55;
    constexpr uint8_t kTail = 0x66;
    std::vector<uint8_t> callbacks;

    uint32_t readWord(const uint8_t *ram, uint32_t address)
    {
        uint32_t word = 0;
        std::memcpy(&word, ram + address, sizeof(word));
        return word;
    }

    void stop(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = 0;
        runtime->requestStop();
    }

    void recordCallback(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t callbackData = GPR_U32(ctx, 5);
        const uint32_t payload = readWord(ram, callbackData + 8);
        const uint32_t length = readWord(ram, callbackData + 12);
        if (length == 4 && payload < PS2_RAM_SIZE)
            callbacks.push_back(ram[payload]);
        stop(ram, ctx, runtime);
    }

    void writeFixture(const std::filesystem::path &path)
    {
        std::array<uint8_t, 2 * kSector> bytes{};
        const std::array<uint8_t, 13> first = {
            0, 0, 1, 0xc0, 0, 7, 0x80, 0, 0, kFirst, 0x77, 0x77, 0x77};
        auto last = first;
        last[9] = kTail;
        std::memcpy(bytes.data(), first.data(), first.size());
        std::memcpy(bytes.data() + kSector, last.data(), last.size());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (!output)
            throw std::runtime_error("could not write synthetic PSS");
    }

    struct Trial
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE);
        PS2Runtime runtime;

        void start(const std::filesystem::path &disc)
        {
            PS2Runtime::IoPaths paths{};
            paths.elfDirectory = disc;
            paths.hostRoot = disc;
            paths.cdRoot = disc;
            PS2Runtime::setIoPaths(paths);
            ps2_stubs::resetMpegStubState();
            callbacks.clear();
            runtime.registerFunction(kCallback, recordCallback);
            runtime.registerFunction(kIdle, stop);

            const char name[] = "\\TAIL.PSS;1";
            std::memcpy(ram.data() + kGuestPath, name, sizeof(name));
            R5900Context search{};
            SET_GPR_U32(&search, 4, kGuestFileInfo);
            SET_GPR_U32(&search, 5, kGuestPath);
            ps2_stubs::sceCdSearchFile(ram.data(), &search, nullptr);
            if (GPR_U32(&search, 2) != 1 || readWord(ram.data(), kGuestFileInfo + 4) != 2 * kSector)
                throw std::runtime_error("synthetic PSS did not resolve to two sectors");

            R5900Context start{};
            SET_GPR_U32(&start, 4, readWord(ram.data(), kGuestFileInfo));
            ps2_stubs::sceCdStStart(ram.data(), &start, nullptr);
            if (GPR_U32(&start, 2) != 1)
                throw std::runtime_error("CD stream did not start");

            R5900Context callback{};
            SET_GPR_U32(&callback, 4, kMpeg);
            SET_GPR_U32(&callback, 5, 2);
            SET_GPR_U32(&callback, 6, 0);
            SET_GPR_U32(&callback, 7, kCallback);
            ps2_stubs::sceMpegAddStrCallback(ram.data(), &callback, &runtime);
        }

        // Untimed reads fill the ring deterministically. EOF polls use the real scheduler.
        uint32_t read(uint32_t address, uint32_t mode, PS2Runtime *timedRuntime = nullptr)
        {
            R5900Context read{};
            SET_GPR_U32(&read, 4, 1);
            SET_GPR_U32(&read, 5, address);
            SET_GPR_U32(&read, 6, mode);
            SET_GPR_U32(&read, 7, kGuestError);
            ps2_stubs::sceCdStRead(ram.data(), &read, timedRuntime);
            if (readWord(ram.data(), kGuestError) != 0)
                throw std::runtime_error("CD stream returned an error");
            return GPR_U32(&read, 2);
        }

        uint32_t demux(uint32_t address)
        {
            R5900Context idle{};
            idle.pc = kIdle;
            runtime.eeScheduler().reset(ram.data(), idle);
            R5900Context demux{};
            SET_GPR_U32(&demux, 4, kMpeg);
            SET_GPR_U32(&demux, 5, address);
            SET_GPR_U32(&demux, 6, kSector);
            SET_GPR_U32(&demux, 7, kRing);
            SET_GPR_U32(&demux, 8, 2 * kSector);
            ps2_stubs::sceMpegDemuxPssRing(ram.data(), &demux, &runtime);
            runtime.eeScheduler().run();
            return GPR_U32(&demux, 2);
        }

        uint32_t ended()
        {
            R5900Context query{};
            SET_GPR_U32(&query, 4, kMpeg);
            ps2_stubs::sceMpegIsEnd(ram.data(), &query, &runtime);
            return GPR_U32(&query, 2);
        }
    };

    enum class Scenario { NoPoll, Poll, Stop, PalDirectFile, FullQueue };

    void testPlaybackActivity()
    {
        Trial trial;
        ps2_stubs::resetMpegStubState();
        std::vector<uint8_t> emptyState;
        std::string error;
        if (ps2_stubs::mpegPlaybackActive() || !ps2_stubs::captureMpegState(emptyState, error))
            throw std::runtime_error("reset left a movie active");

        constexpr uint32_t otherMpeg = kMpeg + 0x100;
        ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpeg);
        ps2_stubs::enqueueMpegDecodedFrameForTesting(otherMpeg);
        if (!ps2_stubs::mpegPlaybackActive())
            throw std::runtime_error("decoder registration did not mark playback active");

        R5900Context remove{};
        SET_GPR_U32(&remove, 4, kMpeg);
        ps2_stubs::sceMpegDelete(trial.ram.data(), &remove, &trial.runtime);
        if (!ps2_stubs::mpegPlaybackActive())
            throw std::runtime_error("deleting one decoder hid the other");
        SET_GPR_U32(&remove, 4, otherMpeg);
        ps2_stubs::sceMpegDelete(trial.ram.data(), &remove, &trial.runtime);
        if (ps2_stubs::mpegPlaybackActive())
            throw std::runtime_error("deleting the last decoder left playback active");

        ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpeg);
        if (!ps2_stubs::restoreMpegState(emptyState, error) || ps2_stubs::mpegPlaybackActive())
            throw std::runtime_error("restoring an idle state left a movie active");

        ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpeg);
        R5900Context init{};
        ps2_stubs::sceMpegInit(trial.ram.data(), &init, &trial.runtime);
        if (ps2_stubs::mpegPlaybackActive())
            throw std::runtime_error("reinitializing MPEG left a movie active");
    }

    void run(const std::filesystem::path &disc, Scenario scenario, uint32_t mode = 0)
    {
        Trial trial;
        trial.start(disc);
        if (trial.read(kRing, mode) != 1 || trial.demux(kRing) != kSector ||
            callbacks != std::vector<uint8_t>{kFirst})
            throw std::runtime_error("first sector did not reach the audio callback");
        if (trial.read(kRing + kSector, mode) != 1 || trial.ended())
            throw std::runtime_error("last read ended playback before demux");

        if (scenario == Scenario::Stop || scenario == Scenario::PalDirectFile)
        {
            if (scenario == Scenario::Stop)
            {
                R5900Context stopCd{};
                ps2_stubs::sceCdStStop(trial.ram.data(), &stopCd, &trial.runtime);
                if (GPR_U32(&stopCd, 2) != 1)
                    throw std::runtime_error("explicit stop failed");
            }
            else
            {
                // The PAL override signals the exact file boundary, excluding CD padding.
                ps2_stubs::notifyMpegCdStreamEof(&trial.runtime);
            }
            if (!trial.ended() || callbacks != std::vector<uint8_t>{kFirst})
                throw std::runtime_error("explicit EOF waited on unread CD bytes");
            return;
        }

        if (scenario != Scenario::NoPoll)
        {
            for (int poll = 0; poll < 2; ++poll)
                if (trial.read(kRing, mode, &trial.runtime) != 0 || trial.ended())
                    throw std::runtime_error("empty CD poll discarded the pending tail");
        }
        if (scenario == Scenario::FullQueue)
        {
            for (int i = 0; i < 8; ++i)
                ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpeg);
            if (trial.demux(kRing + kSector) != 0 || callbacks != std::vector<uint8_t>{kFirst})
                throw std::runtime_error("pending EOF bypassed picture backpressure");

            R5900Context picture{};
            SET_GPR_U32(&picture, 4, kMpeg);
            SET_GPR_U32(&picture, 5, kRing + 2 * kSector);
            ps2_stubs::sceMpegGetPicture(trial.ram.data(), &picture, &trial.runtime);
        }

        if (trial.demux(kRing + kSector) != kSector || callbacks != std::vector<uint8_t>{kFirst, kTail})
            throw std::runtime_error("last sector did not reach its callback exactly once");
        if (trial.ended() != (scenario != Scenario::FullQueue))
            throw std::runtime_error("incorrect EOF after demux with or without queued pictures");
    }
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: mpeg_cd_drain <scratch-disc-directory>\n";
        return 2;
    }
    try
    {
        const std::filesystem::path disc = std::filesystem::absolute(argv[1]);
        testPlaybackActivity();
        writeFixture(disc / "tail.pss");
        run(disc, Scenario::NoPoll);
        run(disc, Scenario::Poll, 0);
        run(disc, Scenario::Poll, 1);
        run(disc, Scenario::Stop);
        run(disc, Scenario::PalDirectFile);
        run(disc, Scenario::FullQueue);
    }
    catch (const std::exception &error)
    {
        std::cerr << "MPEG CD drain: " << error.what() << '\n';
        return 1;
    }
}
