#include "native/sound_mixer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using ps2x::iop::AudioDeviceTiming;
    using ps2x::iop::detail::SoundMixer;
    using namespace std::chrono_literals;
    constexpr uint64_t kCycles = SoundMixer::CyclesPerSample;
    constexpr uint32_t kLead = 1024u;
    constexpr uint64_t kStart = 10000u * kCycles;
    constexpr int kMusic = 18, kEffect = 6;
    constexpr auto kHostStart = SoundMixer::Clock::time_point{} + 1s;

    void expect(bool condition, const char *message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    class Fixture
    {
    public:
        Fixture() { start(); }

        void start()
        {
            auto lock = mixer.hold();
            for (const int voice : {kMusic, kEffect})
            {
                mixer.setStart(voice, voice * 0x1000u);
                mixer.setPitch(voice, 0x1000u);
                mixer.setAdsr1(voice, 0x80ffu);
                mixer.setAdsr2(voice, 0x5fcfu);
                mixer.keyOn(0, 1u << voice);
            }
            mixer.setStreamVoices(0, 1u << kMusic, true);
        }

        void pull(size_t frames, AudioDeviceTiming timing = AudioDeviceTiming::Disabled,
                  SoundMixer::Clock::time_point now = {})
        {
            std::vector<int16_t> stereo(frames * 2u);
            expect(mixer.readOutput(stereo.data(), frames, timing, now) == frames,
                   "The callback must keep supplying frames");
        }

        void pullBurst(size_t frames, AudioDeviceTiming timing = AudioDeviceTiming::Disabled,
                       SoundMixer::Clock::time_point now = {})
        {
            // The host can issue several stream reads before the guest advances.
            while (frames != 0u)
            {
                const size_t request = std::min<size_t>(frames, 512u);
                pull(request, timing, now);
                frames -= request;
            }
        }

        void pullDeviceBuffer(size_t sourceFrames, size_t outputFrames, SoundMixer::Clock::time_point now,
                              AudioDeviceTiming timing = AudioDeviceTiming::RetainBurstCredit)
        {
            pullBurst(sourceFrames, timing, now);
            mixer.finishAudioDeviceBuffer(outputFrames);
        }

        SoundMixer mixer;
    };

    void testLeadAndEffects()
    {
        Fixture fixture;
        auto &mixer = fixture.mixer;
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) == kMusic * 0x1000u && mixer.envelope(kMusic) == 0u,
               "The stream must hold until the IOP clock is known");
        expect(mixer.nextAddress(kEffect) > kEffect * 0x1000u && mixer.envelope(kEffect) > 0u,
               "Effects must advance on the audio clock");

        mixer.advanceTo(kStart);
        fixture.pull(kLead);
        const auto musicAtLimit = mixer.nextAddress(kMusic);
        const auto envelopeAtLimit = mixer.envelope(kMusic);
        const auto effectAtLimit = mixer.nextAddress(kEffect);
        expect(musicAtLimit > kMusic * 0x1000u, "The stream must use the bounded lookahead");
        fixture.pull(4u * kLead);
        expect(mixer.nextAddress(kMusic) == musicAtLimit && mixer.envelope(kMusic) == envelopeAtLimit,
               "The stream cursor and envelope must hold when the guest stops");
        expect(mixer.nextAddress(kEffect) > effectAtLimit, "A stalled stream must leave effects running");

        mixer.advanceTo(kStart + 256u * kCycles);
        fixture.pull(256u);
        const auto musicAfterRecovery = mixer.nextAddress(kMusic);
        expect(musicAfterRecovery > musicAtLimit, "Guest progress must let the stream recover");
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) == musicAfterRecovery, "Recovery must not renew the lookahead budget");

        mixer.setStreamVoices(0, 1u << kMusic, false);
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) > musicAfterRecovery, "A released stream slot must return to pull timing");
    }

    void testBacklogAndClockRewind()
    {
        Fixture paused, reference;
        paused.mixer.advanceTo(kStart);
        reference.mixer.advanceTo(kStart);
        reference.pull(kLead);
        reference.mixer.advanceTo(kStart + kLead * kCycles);
        reference.pull(kLead);

        paused.pull(kLead);
        const auto beforeGap = paused.mixer.nextAddress(kMusic);
        paused.mixer.advanceTo(kStart + 48000u * kCycles);
        paused.pull(4u * kLead);
        expect(paused.mixer.nextAddress(kMusic) > beforeGap, "Guest progress must reopen the stream budget");
        reference.mixer.advanceTo(kStart + 2u * kLead * kCycles);
        reference.pull(kLead);
        expect(paused.mixer.nextAddress(kMusic) == reference.mixer.nextAddress(kMusic),
               "After a device pause, stale guest credit must be capped");

        paused.mixer.advanceTo(kStart);
        const auto beforeRewind = paused.mixer.nextAddress(kMusic);
        paused.pull(kLead);
        const auto afterRewind = paused.mixer.nextAddress(kMusic);
        paused.pull(kLead);
        expect(afterRewind > beforeRewind && paused.mixer.nextAddress(kMusic) == afterRewind,
               "A backwards clock must rebase without unlimited credit");
    }

    void testBatchedDeviceRequests()
    {
        constexpr uint64_t regularFrames = 1200u;
        constexpr uint64_t burstFrames = regularFrames * 3u;
        constexpr uint64_t boundedFrames = kLead * 2u;
        Fixture regular, batched, bounded;
        for (Fixture *fixture : {&regular, &batched, &bounded})
        {
            fixture->mixer.advanceTo(kStart);
            fixture->pullBurst(kLead);
        }

        for (uint64_t burst = 1; burst <= 3; ++burst)
        {
            for (uint64_t step = 1; step <= 3; ++step)
            {
                const uint64_t elapsed = ((burst - 1u) * 3u + step) * regularFrames;
                regular.mixer.advanceTo(kStart + elapsed * kCycles);
                regular.pullBurst(regularFrames);
            }

            batched.mixer.advanceTo(kStart + burst * burstFrames * kCycles);
            batched.pullBurst(burstFrames);
            bounded.mixer.advanceTo(kStart + burst * boundedFrames * kCycles);
            bounded.pullBurst(boundedFrames);

            expect(batched.mixer.nextAddress(kMusic) == bounded.mixer.nextAddress(kMusic),
                   "Batched reads can use at most two windows of guest credit");
            expect(batched.mixer.nextAddress(kMusic) < regular.mixer.nextAddress(kMusic),
                   "Discarded credit leaves the stream cursor behind regular reads");
            expect(batched.mixer.nextAddress(kEffect) == regular.mixer.nextAddress(kEffect),
                   "One-shots consume the same host frames with either callback schedule");
        }
    }

    void testContinuousDeviceCredit()
    {
        Fixture regular, batched, measureOnly;
        for (auto *fixture : {&regular, &batched, &measureOnly})
            fixture->mixer.advanceTo(kStart);
        regular.pullDeviceBuffer(1200, 1200, kHostStart);
        batched.pullDeviceBuffer(3600, 3308, kHostStart);
        measureOnly.pullDeviceBuffer(3600, 3308, kHostStart, AudioDeviceTiming::Measure);
        expect(regular.mixer.nextAddress(kMusic) == batched.mixer.nextAddress(kMusic) &&
                   batched.mixer.nextAddress(kMusic) == measureOnly.mixer.nextAddress(kMusic),
               "Before a measured device period, streamed audio keeps the original lookahead");

        for (uint64_t period = 1; period <= 3; ++period)
        {
            for (uint64_t chunk = 1; chunk <= 3; ++chunk)
            {
                const uint64_t step = (period - 1) * 3u + chunk;
                regular.mixer.advanceTo(kStart + step * 1200u * kCycles);
                regular.pullDeviceBuffer(1200, 1200, kHostStart + step * 25ms);
            }
            const auto time = kHostStart + period * 75ms + (period == 2 ? 19ms : 0ms);
            const uint64_t cycle = kStart + period * 3600u * kCycles;
            batched.mixer.advanceTo(cycle);
            measureOnly.mixer.advanceTo(cycle);
            // The longer interval remains continuous at the 48 kHz source rate.
            // Interpreting 44.1 kHz output counts as source frames would drop credit.
            batched.pullDeviceBuffer(3600, period == 2 ? 3307 : 3308, time);
            measureOnly.pullDeviceBuffer(3600, 3308, time, AudioDeviceTiming::Measure);
            expect(batched.mixer.nextAddress(kMusic) == regular.mixer.nextAddress(kMusic),
                   "Continuous device bursts preserve the ADPCM cursor across split callbacks");
            expect(batched.mixer.nextAddress(kMusic) > measureOnly.mixer.nextAddress(kMusic),
                   "Measurement mode must preserve the original credit policy");
            expect(batched.mixer.nextAddress(kEffect) == measureOnly.mixer.nextAddress(kEffect),
                   "Device burst credit must leave the one-shot cursor on the host clock");
        }
    }

    void testDevicePeriodChangeAndPause()
    {
        Fixture experiment, measureOnly;
        auto both = [&](uint64_t guestFrames, size_t frames, SoundMixer::Clock::time_point now) {
            experiment.mixer.advanceTo(kStart + guestFrames * kCycles);
            measureOnly.mixer.advanceTo(kStart + guestFrames * kCycles);
            experiment.pullDeviceBuffer(frames, frames, now);
            measureOnly.pullDeviceBuffer(frames, frames, now, AudioDeviceTiming::Measure);
        };
        both(0, 1200, kHostStart);
        both(3600, 3600, kHostStart + 75ms);
        expect(experiment.mixer.nextAddress(kMusic) == measureOnly.mixer.nextAddress(kMusic),
               "The first longer device period must use bounded credit until its size has been observed");
        both(7200, 3600, kHostStart + 150ms);
        expect(experiment.mixer.nextAddress(kMusic) > measureOnly.mixer.nextAddress(kMusic),
               "A completed buffer must update the measured device cadence");

        Fixture paused, pauseReference;
        for (auto *fixture : {&paused, &pauseReference})
            fixture->mixer.advanceTo(kStart);
        paused.pullDeviceBuffer(3600, 3600, kHostStart);
        pauseReference.pullDeviceBuffer(3600, 3600, kHostStart, AudioDeviceTiming::Measure);
        for (auto *fixture : {&paused, &pauseReference})
            fixture->mixer.advanceTo(kStart + 48000u * kCycles);
        paused.pullDeviceBuffer(3600, 3600, kHostStart + 1s);
        pauseReference.pullDeviceBuffer(3600, 3600, kHostStart + 1s, AudioDeviceTiming::Measure);
        expect(paused.mixer.nextAddress(kMusic) == pauseReference.mixer.nextAddress(kMusic),
               "A stale device pause must use the original bounded rebase");
        const auto afterPause = paused.mixer.nextAddress(kMusic);
        paused.pullDeviceBuffer(3600, 3600, kHostStart + 1075ms);
        expect(paused.mixer.nextAddress(kMusic) == afterPause,
               "Device bursts cannot renew lookahead while the guest is stopped");
    }

    void testDeviceClockRewindResetAndRestore()
    {
        Fixture experiment, measureOnly;
        auto both = [&](uint64_t cycle, SoundMixer::Clock::time_point now) {
            experiment.mixer.advanceTo(cycle);
            measureOnly.mixer.advanceTo(cycle);
            experiment.pullDeviceBuffer(3600, 3600, now);
            measureOnly.pullDeviceBuffer(3600, 3600, now, AudioDeviceTiming::Measure);
        };
        both(kStart, kHostStart);
        both(kStart - 1200u * kCycles, kHostStart + 75ms);
        both(kStart + 2400u * kCycles, kHostStart + 150ms);
        expect(experiment.mixer.nextAddress(kMusic) == measureOnly.mixer.nextAddress(kMusic),
               "Clock rewind must invalidate the in-progress device period");
        both(kStart + 6000u * kCycles, kHostStart + 225ms);
        expect(experiment.mixer.nextAddress(kMusic) > measureOnly.mixer.nextAddress(kMusic),
               "Only a full period after rewind may restore burst credit");

        std::string error;
        std::vector<uint8_t> snapshot;
        expect(experiment.mixer.captureState(snapshot, error), "Could not save the mixer state");
        expect(experiment.mixer.restoreState(snapshot, error) && measureOnly.mixer.restoreState(snapshot, error),
               "Could not restore the shared mixer state");
        const auto restored = experiment.mixer.nextAddress(kMusic);
        experiment.pullDeviceBuffer(3600, 3600, kHostStart + 300ms);
        expect(experiment.mixer.nextAddress(kMusic) == restored,
               "Device period metadata cannot restart a restored voice without guest time");
        measureOnly.pullDeviceBuffer(3600, 3600, kHostStart + 300ms, AudioDeviceTiming::Measure);
        both(kStart, kHostStart + 375ms);
        expect(experiment.mixer.nextAddress(kMusic) == measureOnly.mixer.nextAddress(kMusic),
               "Restore must rebase the stream clock independently of the device cadence");

        for (auto *fixture : {&experiment, &measureOnly})
        {
            fixture->mixer.reset();
            fixture->start();
        }
        both(kStart, kHostStart + 450ms);
        expect(experiment.mixer.nextAddress(kMusic) == measureOnly.mixer.nextAddress(kMusic),
               "Reset must clear both guest credit and the measured device period");
    }

    void testDeviceCreditLeavesPcmUnchanged()
    {
        Fixture experiment, measureOnly;
        std::array<uint8_t, 0x400> pcm;
        pcm.fill(0x20u);
        uint32_t refills[2]{};
        auto setup = [&](SoundMixer &mixer, uint32_t &refillCount) {
            mixer.setRouting(1, 0xc0u);
            mixer.setInputVolume(1, 0x7fffu, 0x7fffu);
            mixer.setMasterVolume(1, 0x3fffu, 0x3fffu);
            mixer.pushInputBlock(1, pcm.data());
            mixer.pushInputBlock(1, pcm.data());
            mixer.setInputRefill([&, mixerPtr = &mixer, count = &refillCount](int core) {
                ++*count;
                mixerPtr->pushInputBlock(core, pcm.data());
            });
        };
        setup(experiment.mixer, refills[0]);
        setup(measureOnly.mixer, refills[1]);
        std::vector<int16_t> outA(3600u * 2u), outB(outA.size());
        for (unsigned period = 0; period < 2; ++period)
        {
            const auto time = kHostStart + period * 75ms;
            const uint64_t cycle = kStart + period * 3600u * kCycles;
            experiment.mixer.advanceTo(cycle);
            measureOnly.mixer.advanceTo(cycle);
            experiment.mixer.readOutput(outA.data(), 3600, AudioDeviceTiming::RetainBurstCredit, time);
            measureOnly.mixer.readOutput(outB.data(), 3600, AudioDeviceTiming::Measure, time);
            experiment.mixer.finishAudioDeviceBuffer(3600);
            measureOnly.mixer.finishAudioDeviceBuffer(3600);
            expect(outA[0] != 0 && outA == outB && refills[0] > 0u && refills[0] == refills[1],
                   "ADPCM burst credit must preserve PCM samples and refill cadence");
        }
        expect(experiment.mixer.nextAddress(kMusic) > measureOnly.mixer.nextAddress(kMusic),
               "The PCM comparison must exercise a buffer that actually retains ADPCM credit");
    }

    void testStreamHoldEnvelope()
    {
        SoundMixer mixer;
        constexpr int voice = 24 + kMusic;
        constexpr uint32_t mask = 1u << kMusic;
        constexpr uint32_t address = 0x1000u;
        std::array<uint8_t, 16> block;
        block.fill(0x44u); // Constant nonzero ADPCM signal.
        block[0] = 0;
        block[1] = 7; // Start and end a repeating block.
        mixer.writeRam(address, block.data(), block.size());
        mixer.setStart(voice, address);
        mixer.setPitch(voice, 0x1000u);
        mixer.setVolume(voice, 0x3fffu, 0x3fffu);
        mixer.setAdsr1(voice, 0x00ffu);
        mixer.setAdsr2(voice, 0x1fc0u);
        mixer.setDry(1, mask, mask);
        mixer.setRouting(1, 0xc00u);
        mixer.setMasterVolume(1, 0x3fffu, 0x3fffu);
        mixer.keyOn(1, mask);
        mixer.setStreamVoices(1, mask, true);
        mixer.advanceTo(kStart);

        std::array<int16_t, (kLead + 64u) * 2u> stereo{};
        mixer.readOutput(stereo.data(), kLead + 8u);
        const auto last = stereo[kLead * 2u - 2u];
        const auto firstHeld = stereo[kLead * 2u];
        const auto laterHeld = stereo[(kLead + 7u) * 2u];
        expect(last > 1000 && firstHeld < last && firstHeld > last * 9 / 10,
               "Hold must fade from the last stream sample");
        expect(laterHeld < firstHeld && laterHeld > 0, "Hold must decay across callback blocks");
        mixer.readOutput(stereo.data(), 64u);
        expect(stereo[0] < laterHeld && stereo[0] > 0 && stereo[126] == 0,
               "The remaining hold must fade into silence");
        mixer.advanceTo(kStart + 64u * kCycles);
        mixer.readOutput(stereo.data(), 64u);
        expect(stereo[0] > 0 && stereo[0] < last / 10 && stereo[126] == last,
               "Stream recovery must fade back to its regular level");
    }

    void testResetAndRestore()
    {
        Fixture fixture;
        auto &mixer = fixture.mixer;
        mixer.advanceTo(kStart);
        fixture.pull(kLead);
        const auto savedCursor = mixer.nextAddress(kMusic);
        std::vector<uint8_t> data;
        std::string error;
        expect(mixer.captureState(data, error), "Could not save the mixer state");
        mixer.advanceTo(kStart + kLead * kCycles);
        fixture.pull(kLead);
        expect(mixer.restoreState(data, error), "Could not restore the mixer state");
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) == savedCursor, "Load must discard clock credit from the abandoned timeline");
        mixer.advanceTo(kStart);
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) > savedCursor, "A restored stream must recover with the new clock");

        mixer.reset();
        fixture.start();
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) == kMusic * 0x1000u, "Reset must discard clock credit");
        mixer.advanceTo(kStart);
        fixture.pull(kLead);
        expect(mixer.nextAddress(kMusic) > kMusic * 0x1000u, "A new stream must recover after reset");
    }

    void testRestoreWhileDevicePulls()
    {
        Fixture fixture;
        auto &mixer = fixture.mixer;
        mixer.advanceTo(kStart);
        fixture.pull(kLead / 2u);
        const auto savedCursor = mixer.nextAddress(kMusic);
        std::vector<uint8_t> data;
        std::string error;
        expect(mixer.captureState(data, error), "Could not save the mixer state");

        std::atomic<unsigned> callbacks{0};
        std::jthread device([&](std::stop_token stop) {
            std::array<int16_t, 128> stereo{};
            while (!stop.stop_requested())
            {
                mixer.readOutput(stereo.data(), stereo.size() / 2u);
                callbacks.fetch_add(1, std::memory_order_release);
            }
        });
        while (callbacks.load(std::memory_order_acquire) == 0u)
            std::this_thread::yield();
        const unsigned beforeLoad = callbacks.load(std::memory_order_acquire);
        expect(mixer.restoreState(data, error), "Could not restore while the audio device was pulling");
        while (callbacks.load(std::memory_order_acquire) <= beforeLoad + kLead / 64u)
            std::this_thread::yield();
        device.request_stop();
        device.join();
        expect(mixer.nextAddress(kMusic) == savedCursor, "Device pulls must preserve the restored cursor until new guest time");
    }
}

int main()
{
    try
    {
        testLeadAndEffects();
        testBacklogAndClockRewind();
        testBatchedDeviceRequests();
        testContinuousDeviceCredit();
        testDevicePeriodChangeAndPause();
        testDeviceClockRewindResetAndRestore();
        testDeviceCreditLeavesPcmUnchanged();
        testStreamHoldEnvelope();
        testResetAndRestore();
        testRestoreWhileDevicePulls();
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
