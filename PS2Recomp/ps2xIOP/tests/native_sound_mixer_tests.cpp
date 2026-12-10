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
            expect(mixer.readOutput(stereo.data(), frames, timing, now) == frames, "The callback must keep supplying frames");
        }

        void pullBuffer(size_t frames, SoundMixer::Clock::time_point now,
                        AudioDeviceTiming timing = AudioDeviceTiming::RetainBurstCredit)
        {
            // A device buffer can need several requests from the 48 kHz stream.
            while (frames != 0u)
            {
                const auto request = std::min<size_t>(frames, 512u);
                pull(request, timing, now);
                frames -= request;
            }
            mixer.finishAudioDeviceBuffer();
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

    void testContinuousDeviceBurst()
    {
        Fixture regular, batched, baseline;
        for (auto *fixture : {&regular, &batched, &baseline})
            fixture->mixer.advanceTo(kStart);
        regular.pullBuffer(1200u, kHostStart);
        batched.pullBuffer(3600u, kHostStart);
        baseline.pullBuffer(3600u, kHostStart, AudioDeviceTiming::Disabled);
        expect(batched.mixer.nextAddress(kMusic) == baseline.mixer.nextAddress(kMusic),
               "The first device buffer must keep the original lookahead");

        for (unsigned period = 1; period <= 3; ++period)
        {
            for (unsigned chunk = 1; chunk <= 3; ++chunk)
            {
                const auto step = (period - 1u) * 3u + chunk;
                regular.mixer.advanceTo(kStart + step * 1200u * kCycles);
                regular.pullBuffer(1200u, kHostStart + step * 25ms);
            }
            const auto cycle = kStart + period * 3600u * kCycles;
            const auto time = kHostStart + period * 75ms;
            batched.mixer.advanceTo(cycle);
            baseline.mixer.advanceTo(cycle);
            batched.pullBuffer(3600u, time);
            baseline.pullBuffer(3600u, time, AudioDeviceTiming::Disabled);
            expect(batched.mixer.nextAddress(kMusic) == regular.mixer.nextAddress(kMusic),
                   "Continuous device bursts must keep pace with regularly requested ADPCM");
            expect(batched.mixer.nextAddress(kMusic) > baseline.mixer.nextAddress(kMusic),
                   "The original bounded backlog must reproduce the growing cursor delay");
            expect(batched.mixer.nextAddress(kEffect) == baseline.mixer.nextAddress(kEffect),
                   "Retaining ADPCM credit must keep effects on the device clock");
        }
    }

    void testDiscontinuousDeviceBurst()
    {
        constexpr auto burst = AudioDeviceTiming::RetainBurstCredit;
        Fixture timed, baseline;
        auto both = [&](uint64_t cycle, size_t frames, SoundMixer::Clock::time_point now) {
            timed.mixer.advanceTo(cycle);
            baseline.mixer.advanceTo(cycle);
            timed.pullBuffer(frames, now);
            baseline.pullBuffer(frames, now, AudioDeviceTiming::Disabled);
        };
        auto expectBounded = [&](const char *message) {
            expect(timed.mixer.nextAddress(kMusic) == baseline.mixer.nextAddress(kMusic), message);
        };
        both(kStart, 3600u, kHostStart);
        both(kStart + 48000u * kCycles, 3600u, kHostStart + 1s);
        expectBounded("Stale credit must be discarded after a device pause");
        const auto afterPause = timed.mixer.nextAddress(kMusic);
        both(kStart + 48000u * kCycles, 3600u, kHostStart + 1075ms);
        expect(timed.mixer.nextAddress(kMusic) == afterPause,
               "Continuous callbacks cannot renew lookahead while the guest is stopped");

        both(kStart, 3600u, kHostStart + 1150ms);
        both(kStart + 3600u * kCycles, 3600u, kHostStart + 1225ms);
        expectBounded("The buffer spanning a guest clock rewind cannot provide carry credit");

        std::vector<uint8_t> snapshot;
        std::string error;
        expect(timed.mixer.captureState(snapshot, error), "Could not save the mixer state");
        timed.pull(512u, burst, kHostStart + 1300ms);
        expect(timed.mixer.restoreState(snapshot, error) && baseline.mixer.restoreState(snapshot, error),
               "Could not restore the mixer state during a device buffer");
        both(kStart, 3600u, kHostStart + 1300ms);
        both(kStart + 3600u * kCycles, 3600u, kHostStart + 1375ms);
        expectBounded("Only a complete source buffer after restore can supply carry credit");

        both(kStart + 3600u * kCycles, 12001u, kHostStart + 2s);
        both(kStart + 7200u * kCycles, 3600u, kHostStart + 2250ms);
        expectBounded("A source buffer longer than a quarter-second cannot supply carry credit");
    }

    void testDeviceBurstRetainsPcmCredit()
    {
        Fixture timed, baseline;
        std::array<uint8_t, 0x400> pcm;
        pcm.fill(0x20u);
        std::array<unsigned, 2> refills{};
        auto setup = [&](SoundMixer &mixer, unsigned &refillCount) {
            mixer.setRouting(1, 0xc0u);
            mixer.setInputVolume(1, 0x7fffu, 0x7fffu);
            mixer.setMasterVolume(1, 0x3fffu, 0x3fffu);
            mixer.pushInputBlock(1, pcm.data());
            mixer.pushInputBlock(1, pcm.data());
            mixer.setInputRefill([&mixer, &pcm, &refillCount](int core) {
                ++refillCount;
                mixer.pushInputBlock(core, pcm.data());
            });
        };
        setup(timed.mixer, refills[0]);
        setup(baseline.mixer, refills[1]);
        std::vector<int16_t> outTimed(3600u * 2u), outBaseline(3600u * 2u);
        for (unsigned period = 0; period < 2; ++period)
        {
            const auto time = kHostStart + period * 75ms;
            const auto cycle = kStart + period * 3600u * kCycles;
            timed.mixer.advanceTo(cycle);
            baseline.mixer.advanceTo(cycle);
            timed.mixer.readOutput(outTimed.data(), 3600u, AudioDeviceTiming::RetainBurstCredit, time);
            baseline.mixer.readOutput(outBaseline.data(), 3600u);
            timed.mixer.finishAudioDeviceBuffer();
            if (period == 0u)
                expect(outTimed[0] != 0 && outTimed == outBaseline && refills[0] == kLead / 256u && refills[0] == refills[1],
                       "A first device buffer must use the same PCM lookahead with or without retained credit");
        }
        expect(outTimed.back() > 0 && outBaseline.back() == 0 && refills[0] == (kLead + 3600u) / 256u && refills[1] == 3u * kLead / 256u,
               "A continuous burst must use earned guest time for PCM refills");
        expect(timed.mixer.nextAddress(kMusic) > baseline.mixer.nextAddress(kMusic),
               "The shared budget must still retain ADPCM credit alongside PCM");
    }

    void testPcmFollowsGuestClock(AudioDeviceTiming timing)
    {
        SoundMixer mixer;
        mixer.setRouting(1, 0xc0u);
        mixer.setInputVolume(1, 0x7fffu, 0x7fffu);
        mixer.setMasterVolume(1, 0x3fffu, 0x3fffu);
        std::array<uint8_t, 0x400> pcm;
        pcm.fill(0x20u);
        mixer.pushInputBlock(1, pcm.data());
        mixer.pushInputBlock(1, pcm.data());
        unsigned refills = 0u;
        mixer.setInputRefill([&](int core) {
            ++refills;
            mixer.pushInputBlock(core, pcm.data());
        });
        std::array<int16_t, (kLead + 64u) * 2u> stereo{};
        const auto pull = [&](size_t frames, SoundMixer::Clock::time_point time) {
            mixer.readOutput(stereo.data(), frames, timing, time);
            if (timing == AudioDeviceTiming::RetainBurstCredit)
                mixer.finishAudioDeviceBuffer();
        };
        pull(64u, kHostStart);
        expect(stereo[0] == 0 && stereo[126] == 0 && refills == 0u,
               "PCM must hold until the guest clock is known");

        mixer.advanceTo(kStart);
        pull(kLead + 8u, kHostStart + 10ms);
        const auto last = stereo[kLead * 2u - 2u];
        const auto firstHeld = stereo[kLead * 2u];
        expect(last > 1000 && firstHeld > last * 9 / 10 && firstHeld < last,
               "PCM must play with bounded lookahead and fade when the guest stops");
        expect(refills == kLead / 256u, "PCM must stop refilling when the guest stops");

        pull(64u, kHostStart + 5s);
        expect(stereo[0] > 0 && stereo[126] == 0 && refills == kLead / 256u,
               "Held PCM must fade to silence without refilling during a long pause");
        mixer.advanceTo(kStart + 256u * kCycles);
        pull(256u, kHostStart + 5010ms);
        expect(stereo[0] > 0 && stereo[0] < last / 10 && stereo[510] == last && refills == kLead / 256u + 1u,
               "PCM must fade back in and refill from its preserved position");

        std::vector<uint8_t> state;
        std::string error;
        expect(mixer.captureState(state, error), "Could not save the PCM mixer state");
        mixer.advanceTo(kStart + 512u * kCycles);
        pull(256u, kHostStart + 5020ms);
        expect(refills == kLead / 256u + 2u, "PCM must advance before restoring the earlier state");
        expect(mixer.restoreState(state, error), "Could not restore the PCM mixer state");
        pull(256u, kHostStart + 5030ms);
        expect(stereo[0] == 0 && stereo[510] == 0 && refills == kLead / 256u + 2u,
               "Loading a PCM stream must discard audio samples and credit from the abandoned timeline");
        mixer.advanceTo(kStart + 256u * kCycles);
        pull(256u, kHostStart + 5040ms);
        expect(stereo[510] == last && refills == kLead / 256u + 3u,
               "Restored PCM must resume from the saved queue when guest time becomes available");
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
        testContinuousDeviceBurst();
        testDiscontinuousDeviceBurst();
        testDeviceBurstRetainsPcmCredit();
        testPcmFollowsGuestClock(AudioDeviceTiming::Disabled);
        testPcmFollowsGuestClock(AudioDeviceTiming::RetainBurstCredit);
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
