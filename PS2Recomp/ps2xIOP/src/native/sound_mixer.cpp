#include "sound_mixer.h"
#include "ps2x/iop/save_state_archive.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr int32_t kFilter0[5] = {0, 60, 115, 98, 122};
        constexpr int32_t kFilter1[5] = {0, 0, -52, -55, -60};

        inline int16_t clamp16(int32_t value)
        {
            return static_cast<int16_t>(std::clamp<int32_t>(value, -32768, 32767));
        }

        bool guestStreamClock()
        {
            static const bool enabled = [] {
                const char *value = std::getenv("PS2X_AUDIO_STREAM_GUEST_CLOCK");
                return value && std::atoi(value) != 0;
            }();
            return enabled;
        }

        bool streamStats()
        {
            static const bool enabled = [] {
                const char *value = std::getenv("PS2X_AUDIO_STREAM_STATS");
                return value && std::atoi(value) != 0;
            }();
            return enabled;
        }
    }

    SoundMixer::SoundMixer()
        : m_ram(kRamWords), m_ring(kRingFrames * 2u)
    {
        reset();
    }

    bool SoundMixer::pullMode()
    {
        // PS2X_AUDIO_PULL=1/0; by default on with SOTC_NATIVE=1 (the mix
        // leaves the game thread), off when recording (PS2X_SPU2_WAV: the
        // recording then follows emulated time, comparable between runs).
        static const bool pull = []
        {
            if (const char *value = std::getenv("PS2X_AUDIO_PULL"))
                return std::atoi(value) != 0;
            if (std::getenv("PS2X_SPU2_WAV"))
                return false;
            const char *native = std::getenv("SOTC_NATIVE");
            return native && std::atoi(native) == 1;
        }();
        return pull;
    }

    void SoundMixer::reset()
    {
        auto lock = hold();
        std::fill(m_ram.begin(), m_ram.end(), uint16_t{0});
        m_voices.fill({});
        for (Core &core : m_cores)
            core = Core{};
        m_inputRefill = nullptr;
        m_cycleValid = false;
        m_streamVoices.fill(0u);
        resetStreamClock();
    }

    void SoundMixer::resetStreamClock()
    {
        m_streamIopCycle.store(kNoStreamTime, std::memory_order_relaxed);
        m_streamLastCycle = kNoStreamTime;
        m_streamSample = 0u;
        resetDeviceClock();
        m_streamStats = {};
        m_lastStreamSends = {};
        m_streamGain = 0;
    }

    void SoundMixer::resetDeviceClock()
    {
        // A reset between source requests leaves only part of a device buffer.
        const bool partial = m_deviceClock.partial || m_deviceClock.requestedFrames != 0u;
        m_deviceClock = {};
        m_deviceClock.partial = partial;
    }

    void SoundMixer::setStreamVoices(int core, uint32_t mask, bool enabled)
    {
        const bool wasActive = (m_streamVoices[0] | m_streamVoices[1]) != 0u;
        if (enabled)
            m_streamVoices[core] |= mask;
        else
            m_streamVoices[core] &= ~mask;
        if (!wasActive && enabled)
        {
            m_streamLastCycle = m_streamIopCycle.load(std::memory_order_relaxed);
            if (m_streamLastCycle != kNoStreamTime)
                m_streamSample = m_streamLastCycle / CyclesPerSample;
        }
        if (!(m_streamVoices[0] | m_streamVoices[1]))
        {
            m_lastStreamSends = {};
            m_streamGain = 0;
        }
    }

    uint32_t SoundMixer::streamBudget(uint32_t frames, size_t deviceBurstFrames, bool trace)
    {
        const uint64_t cycle = m_streamIopCycle.load(std::memory_order_relaxed);
        if (cycle == kNoStreamTime)
            return 0;
        const uint64_t guestSample = cycle / CyclesPerSample;
        if (m_streamLastCycle == kNoStreamTime || cycle < m_streamLastCycle)
        {
            m_streamSample = guestSample;
            if (m_streamLastCycle != kNoStreamTime)
            {
                resetDeviceClock();
                deviceBurstFrames = 0u;
            }
        }
        m_streamLastCycle = cycle;
        // A continuous device buffer can use credit earned since the preceding
        // buffer. The forward limit still depends only on the guest clock.
        const uint64_t carry = std::max<uint64_t>(kStreamLeadFrames, deviceBurstFrames);
        const uint64_t earliest = guestSample > carry ? guestSample - carry : 0u;
        if (m_streamSample < earliest)
        {
            if (trace)
                m_streamStats.discardedFrames += earliest - m_streamSample;
            m_streamSample = earliest;
        }
        const uint64_t limit = guestSample + kStreamLeadFrames;
        const uint32_t available = static_cast<uint32_t>(std::min<uint64_t>(frames, limit - m_streamSample));
        if (trace && deviceBurstFrames != 0u && guestSample > m_streamSample + kStreamLeadFrames)
            m_streamStats.retainedFrames += std::min<uint64_t>(available, guestSample - m_streamSample - kStreamLeadFrames);
        m_streamSample += available;
        return available;
    }

    void SoundMixer::recordDeviceRequest(size_t frames, Clock::time_point now)
    {
        auto &device = m_deviceClock;
        if (device.requestedFrames == 0u)
        {
            if (now == Clock::time_point{})
                now = Clock::now();
            // Raylib requests converter input from this stream. These counts
            // and the corresponding duration use the 48 kHz source rate.
            using SourceFrames = std::chrono::duration<int64_t, std::ratio<1, 48000>>;
            const auto periodWithGrace = SourceFrames(device.previousFrames + kStreamLeadFrames);
            const auto gap = now - device.started;
            const bool continuous = device.previousFrames != 0u && device.started != Clock::time_point{} &&
                                    gap >= Clock::duration::zero() && gap <= periodWithGrace;
            device.continuousFrames = continuous ? device.previousFrames : 0u;
            device.started = now;
        }
        device.requestedFrames += std::min(frames, std::numeric_limits<size_t>::max() - device.requestedFrames);
    }

    void SoundMixer::finishAudioDeviceBuffer(size_t outputFrames)
    {
        if (!pullMode())
            return;
        auto lock = hold();
        auto &device = m_deviceClock;
        if (streamStats())
        {
            m_streamStats.maxDeviceOutputFrames = std::max(m_streamStats.maxDeviceOutputFrames, outputFrames);
            m_streamStats.maxDeviceSourceFrames = std::max(m_streamStats.maxDeviceSourceFrames, device.requestedFrames);
        }
        // Periods larger than a quarter-second are unsuitable for carry.
        device.previousFrames = !device.partial && device.requestedFrames <= kMaxDeviceBurstFrames ? device.requestedFrames : 0u;
        device.requestedFrames = device.continuousFrames = 0u;
        device.partial = false;
    }

    void SoundMixer::recordStreamRequest(size_t frames)
    {
        auto &stats = m_streamStats;
        const auto now = std::chrono::steady_clock::now();
        if (stats.lastRequest == std::chrono::steady_clock::time_point{})
            stats.windowStart = now;
        else
        {
            const auto gap = std::chrono::duration_cast<std::chrono::microseconds>(now - stats.lastRequest).count();
            stats.maxRequestGapUs = std::max(stats.maxRequestGapUs, static_cast<uint64_t>(gap));
        }
        stats.lastRequest = now;
        ++stats.requests;
        stats.requestedFrames += frames;
        stats.maxRequestFrames = std::max<uint64_t>(stats.maxRequestFrames, frames);
    }

    void SoundMixer::reportStreamStats()
    {
        auto &stats = m_streamStats;
        const auto elapsed = stats.lastRequest - stats.windowStart;
        if (elapsed < std::chrono::seconds(1))
            return;
        const int count = std::popcount(m_streamVoices[0]) + std::popcount(m_streamVoices[1]);
        const uint64_t cycle = m_streamIopCycle.load(std::memory_order_relaxed);
        std::fprintf(stderr, "[audio-stream] mode=%s voices=%d mixedFrames=%llu heldFrames=%llu"
                     " discardedCreditFrames=%llu retainedCreditFrames=%llu"
                     " pcmSuppliedCoreFrames=%llu pcmRoutedNonzeroCoreFrames=%llu guestIopSample=%llu"
                     " appCallbacks=%llu requestedFrames=%llu maxAppCallbackFrames=%llu maxAppCallbackGapUs=%llu"
                     " maxDeviceOutputFrames=%zu maxDeviceSourceFrames48k=%zu windowMs=%lld\n",
                     guestStreamClock() ? "guest" : "pull", count,
                     static_cast<unsigned long long>(stats.mixedFrames), static_cast<unsigned long long>(stats.heldFrames),
                     static_cast<unsigned long long>(stats.discardedFrames), static_cast<unsigned long long>(stats.retainedFrames),
                     static_cast<unsigned long long>(stats.pcmSuppliedCoreFrames),
                     static_cast<unsigned long long>(stats.pcmRoutedNonzeroCoreFrames),
                     static_cast<unsigned long long>(cycle == kNoStreamTime ? 0u : cycle / CyclesPerSample),
                     static_cast<unsigned long long>(stats.requests), static_cast<unsigned long long>(stats.requestedFrames),
                     static_cast<unsigned long long>(stats.maxRequestFrames), static_cast<unsigned long long>(stats.maxRequestGapUs),
                     stats.maxDeviceOutputFrames, stats.maxDeviceSourceFrames,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
        const auto lastRequest = stats.lastRequest;
        stats = {};
        stats.windowStart = stats.lastRequest = lastRequest;
    }

    int32_t SoundMixer::sweepVolume(uint16_t value)
    {
        // Bit 15 clear: fixed volume, 15-bit signed (bit 14 is the sign).
        // Sweep mode is approximated by its maximum magnitude.
        if (value & 0x8000u)
            return 0x7FFF;
        return static_cast<int16_t>(static_cast<uint16_t>(value << 1u));
    }

    void SoundMixer::setVolume(int voice, uint16_t left, uint16_t right)
    {
        m_voices[voice].volL = sweepVolume(left);
        m_voices[voice].volR = sweepVolume(right);
    }

    void SoundMixer::setPitch(int voice, uint16_t pitch)
    {
        m_voices[voice].pitch = std::min<uint16_t>(pitch, 0x3FFFu);
    }

    void SoundMixer::keyOn(int core, uint32_t mask)
    {
        for (int v = 0; v < 24; ++v)
        {
            if (!(mask & (1u << v)))
                continue;
            Voice &voice = m_voices[core * 24 + v];
            voice.phase = Phase::Attack;
            voice.level = 0;
            voice.envCounter = 0;
            voice.counter = 0;
            voice.prev1 = voice.prev2 = 0;
            voice.history.fill(0);
            voice.next = voice.start;
            voice.blockIndex = 28;
            voice.blockFlags = 0;
        }
    }

    void SoundMixer::keyOff(int core, uint32_t mask)
    {
        for (int v = 0; v < 24; ++v)
        {
            Voice &voice = m_voices[core * 24 + v];
            if ((mask & (1u << v)) && voice.phase != Phase::Off)
            {
                voice.phase = Phase::Release;
                voice.envCounter = 0;
            }
        }
    }

    void SoundMixer::setDry(int core, uint32_t left, uint32_t right)
    {
        m_cores[core].dryL = left;
        m_cores[core].dryR = right;
    }

    void SoundMixer::setWet(int core, uint32_t left, uint32_t right)
    {
        m_cores[core].wetL = left;
        m_cores[core].wetR = right;
    }

    void SoundMixer::setMasterVolume(int core, uint16_t left, uint16_t right)
    {
        Core &c = m_cores[core];
        c.masterRawL = left;
        c.masterRawR = right;
        c.masterL = sweepVolume(left);
        c.masterR = sweepVolume(right);
    }

    void SoundMixer::setReverbVolume(int core, uint16_t left, uint16_t right)
    {
        m_cores[core].reverbL = static_cast<int16_t>(left);
        m_cores[core].reverbR = static_cast<int16_t>(right);
    }

    void SoundMixer::setExternalVolume(int core, uint16_t left, uint16_t right)
    {
        m_cores[core].externalL = static_cast<int16_t>(left);
        m_cores[core].externalR = static_cast<int16_t>(right);
    }

    void SoundMixer::setInputVolume(int core, uint16_t left, uint16_t right)
    {
        m_cores[core].inputL = static_cast<int16_t>(left);
        m_cores[core].inputR = static_cast<int16_t>(right);
    }

    void SoundMixer::setReverbArea(int core, uint32_t startWord, uint32_t endWord)
    {
        m_cores[core].esa = startWord & (kRamWords - 1u);
        m_cores[core].eea = endWord & (kRamWords - 1u);
    }

    void SoundMixer::setReverbPreset(int core, const uint16_t (&offsets)[22], const uint16_t (&coefficients)[10])
    {
        Core &c = m_cores[core];
        for (int i = 0; i < 22; ++i)
            c.revAddr[i] = offsets[i];
        for (int i = 0; i < 10; ++i)
            c.revVol[i] = static_cast<int16_t>(coefficients[i]);
    }

    void SoundMixer::writeRam(uint32_t byteAddress, const uint8_t *source, uint32_t bytes)
    {
        uint32_t word = toWords(byteAddress);
        for (uint32_t i = 0; i + 1u < bytes; i += 2u)
        {
            std::memcpy(&m_ram[word], source + i, 2);
            word = (word + 1u) & (kRamWords - 1u);
        }
    }

    void SoundMixer::readRam(uint32_t byteAddress, uint8_t *destination, uint32_t bytes) const
    {
        uint32_t word = toWords(byteAddress);
        for (uint32_t i = 0; i + 1u < bytes; i += 2u)
        {
            std::memcpy(destination + i, &m_ram[word], 2);
            word = (word + 1u) & (kRamWords - 1u);
        }
    }

    void SoundMixer::clearRam(uint32_t startWord, uint32_t endWord)
    {
        for (uint32_t word = startWord; word <= endWord && word < kRamWords; ++word)
            m_ram[word] = 0;
    }

    void SoundMixer::pushInputBlock(int core, const uint8_t *block)
    {
        Core &c = m_cores[core];
        for (uint32_t i = 0; i < 256u; ++i)
        {
            int16_t left, right;
            std::memcpy(&left, block + i * 2u, 2);
            std::memcpy(&right, block + 512u + i * 2u, 2);
            c.input.push_back({left, right});
        }
    }

    void SoundMixer::decodeBlock(Voice &voice)
    {
        const uint32_t address = voice.next & (kRamWords - 8u);
        const uint16_t header = m_ram[address];
        uint32_t shift = header & 0xFu;
        const uint32_t filter = std::min<uint32_t>((header >> 4u) & 7u, 4u);
        if (shift > 12u)
            shift = 9u;
        voice.blockFlags = static_cast<uint8_t>(header >> 8u);
        voice.blockAddress = address;
        if (voice.blockFlags & 4u)
            voice.loop = address;
        const int32_t f0 = kFilter0[filter], f1 = kFilter1[filter];
        int32_t prev1 = voice.prev1, prev2 = voice.prev2;
        for (uint32_t i = 0; i < 28u; ++i)
        {
            const uint16_t word = m_ram[address + 1u + i / 4u];
            const int32_t nibble = (word >> ((i & 3u) * 4u)) & 0xFu;
            int32_t sample = static_cast<int16_t>(static_cast<uint16_t>(nibble << 12u)) >> shift;
            sample = clamp16(sample + ((prev1 * f0 + prev2 * f1 + 32) >> 6));
            prev2 = prev1;
            prev1 = sample;
            voice.block[i] = static_cast<int16_t>(sample);
        }
        voice.prev1 = prev1;
        voice.prev2 = prev2;
        voice.blockIndex = 0;
    }

    int32_t SoundMixer::nextSample(Voice &voice)
    {
        if (voice.blockIndex >= 28u)
            decodeBlock(voice);
        const int32_t sample = voice.block[voice.blockIndex++];
        if (voice.blockIndex >= 28u)
        {
            // End of block: follow the loop flags.
            if (voice.blockFlags & 1u)
            {
                voice.next = voice.loop;
                if (!(voice.blockFlags & 2u))
                {
                    voice.phase = Phase::Off;
                    voice.level = 0;
                }
            }
            else
            {
                voice.next = (voice.blockAddress + 8u) & (kRamWords - 1u);
            }
        }
        return sample;
    }

    void SoundMixer::tickEnvelope(Voice &voice)
    {
        auto step = [&voice](uint32_t rate, bool increase, bool exponential)
        {
            const int32_t shift = static_cast<int32_t>(rate >> 2u);
            const int32_t stepValue = static_cast<int32_t>(rate & 3u);
            const int32_t base = increase ? (7 - stepValue) : (-8 + stepValue);
            uint32_t cycles = 1u << std::max(0, shift - 11);
            int32_t delta = base * (1 << std::max(0, 11 - shift));
            if (exponential && increase && voice.level > 0x6000)
                cycles *= 4u;
            if (exponential && !increase)
                delta = (delta * voice.level) >> 15;
            if (++voice.envCounter >= cycles)
            {
                voice.envCounter = 0;
                voice.level = std::clamp(voice.level + delta, 0, 0x7FFF);
            }
        };
        switch (voice.phase)
        {
        case Phase::Attack:
            step((voice.adsr1 >> 8u) & 0x7Fu, true, (voice.adsr1 & 0x8000u) != 0u);
            if (voice.level >= 0x7FFF)
            {
                voice.level = 0x7FFF;
                voice.phase = Phase::Decay;
                voice.envCounter = 0;
            }
            break;
        case Phase::Decay:
        {
            step(((voice.adsr1 >> 4u) & 0xFu) << 2u, false, true);
            const int32_t sustain = ((voice.adsr1 & 0xFu) + 1) << 11;
            if (voice.level <= sustain)
            {
                voice.level = std::min(sustain, 0x7FFF);
                voice.phase = Phase::Sustain;
                voice.envCounter = 0;
            }
            break;
        }
        case Phase::Sustain:
            step((voice.adsr2 >> 6u) & 0x7Fu, (voice.adsr2 & 0x4000u) == 0u, (voice.adsr2 & 0x8000u) != 0u);
            break;
        case Phase::Release:
            step((voice.adsr2 & 0x1Fu) << 2u, false, (voice.adsr2 & 0x20u) != 0u);
            if (voice.level <= 0)
            {
                voice.level = 0;
                voice.phase = Phase::Off;
            }
            break;
        case Phase::Off:
            break;
        }
    }

    // One voice over a block: pitch stepping through the decoded ADPCM,
    // 4-point cubic interpolation, envelope, volume. Zero once it stops.
    void SoundMixer::mixVoice(Voice &voice, int32_t *left, int32_t *right, uint32_t frames)
    {
        for (uint32_t i = 0; i < frames; ++i)
        {
            if (voice.phase == Phase::Off)
            {
                std::fill(left + i, left + frames, 0);
                std::fill(right + i, right + frames, 0);
                return;
            }
            voice.counter += voice.pitch;
            while (voice.counter >= 0x1000u && voice.phase != Phase::Off)
            {
                voice.counter -= 0x1000u;
                voice.history[0] = voice.history[1];
                voice.history[1] = voice.history[2];
                voice.history[2] = voice.history[3];
                voice.history[3] = static_cast<int16_t>(nextSample(voice));
            }
            const float t = static_cast<float>(voice.counter) / 4096.0f;
            const float p0 = voice.history[0], p1 = voice.history[1], p2 = voice.history[2], p3 = voice.history[3];
            const float interpolated = p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
            tickEnvelope(voice);
            const int32_t sample = (clamp16(static_cast<int32_t>(interpolated)) * voice.level) >> 15;
            left[i] = (sample * voice.volL) >> 15;
            right[i] = (sample * voice.volR) >> 15;
        }
    }

    // PS1/PS2 reverb at 24 kHz: every other sample consumes the averaged
    // input of two samples; the output is interpolated in between.
    void SoundMixer::reverb(Core &core, int32_t inL, int32_t inR, int32_t &outL, int32_t &outR)
    {
        core.revInL += inL;
        core.revInR += inR;
        core.reverbOdd = !core.reverbOdd;
        if (core.reverbOdd)
        {
            outL = (core.revPrevL + core.revOutL) / 2;
            outR = (core.revPrevR + core.revOutR) / 2;
            return;
        }
        const int32_t Lin0 = core.revInL / 2, Rin0 = core.revInR / 2;
        core.revInL = core.revInR = 0;
        core.revPrevL = core.revOutL;
        core.revPrevR = core.revOutR;

        const uint32_t esa = core.esa;
        const uint32_t eea = std::max(core.eea, esa);
        const uint32_t size = eea - esa + 1u;
        if (!core.reverbOn || size < 0x100u)
        {
            core.revOutL = core.revOutR = 0;
            outL = core.revPrevL;
            outR = core.revPrevR;
            return;
        }
        const auto &A = core.revAddr;
        const auto &V = core.revVol;
        // Offsets land within one wrap of the work area in practice: a
        // compare instead of a division (the Vita's Cortex-A9 has no integer
        // divide; this runs ~40 times per sample).
        const int32_t isize = static_cast<int32_t>(size);
        auto index = [&](int64_t offset) -> uint32_t
        {
            int32_t position = static_cast<int32_t>(core.reverbX) + static_cast<int32_t>(offset);
            if (position >= isize)
            {
                position -= isize;
                if (position >= isize)
                    position %= isize;
            }
            else if (position < 0)
            {
                position += isize;
                if (position < 0)
                {
                    position %= isize;
                    if (position < 0)
                        position += isize;
                }
            }
            return esa + static_cast<uint32_t>(position);
        };
        auto rd = [&](int64_t offset) -> int32_t { return static_cast<int16_t>(m_ram[index(offset)]); };
        auto wr = [&](int64_t offset, int32_t value) { m_ram[index(offset)] = static_cast<uint16_t>(clamp16(value)); };
        auto mul = [](int32_t a, int32_t b) -> int32_t { return (a * b) >> 15; };

        const int32_t Lin = mul(Lin0, V[8]);
        const int32_t Rin = mul(Rin0, V[9]);
        const int64_t dAPF1 = A[0], dAPF2 = A[1], mLSAME = A[2], mRSAME = A[3], mLCOMB1 = A[4], mRCOMB1 = A[5],
                      mLCOMB2 = A[6], mRCOMB2 = A[7], dLSAME = A[8], dRSAME = A[9], mLDIFF = A[10], mRDIFF = A[11],
                      mLCOMB3 = A[12], mRCOMB3 = A[13], mLCOMB4 = A[14], mRCOMB4 = A[15], dLDIFF = A[16], dRDIFF = A[17],
                      mLAPF1 = A[18], mRAPF1 = A[19], mLAPF2 = A[20], mRAPF2 = A[21];
        const int32_t vIIR = V[0], vWALL = V[5], vAPF1 = V[6], vAPF2 = V[7];

        wr(mLSAME, mul(clamp16(Lin + mul(rd(dLSAME), vWALL) - rd(mLSAME - 1)), vIIR) + rd(mLSAME - 1));
        wr(mRSAME, mul(clamp16(Rin + mul(rd(dRSAME), vWALL) - rd(mRSAME - 1)), vIIR) + rd(mRSAME - 1));
        wr(mLDIFF, mul(clamp16(Lin + mul(rd(dRDIFF), vWALL) - rd(mLDIFF - 1)), vIIR) + rd(mLDIFF - 1));
        wr(mRDIFF, mul(clamp16(Rin + mul(rd(dLDIFF), vWALL) - rd(mRDIFF - 1)), vIIR) + rd(mRDIFF - 1));

        int32_t Lout = clamp16(mul(V[1], rd(mLCOMB1)) + mul(V[2], rd(mLCOMB2)) + mul(V[3], rd(mLCOMB3)) + mul(V[4], rd(mLCOMB4)));
        int32_t Rout = clamp16(mul(V[1], rd(mRCOMB1)) + mul(V[2], rd(mRCOMB2)) + mul(V[3], rd(mRCOMB3)) + mul(V[4], rd(mRCOMB4)));

        Lout = clamp16(Lout - mul(vAPF1, rd(mLAPF1 - dAPF1)));
        wr(mLAPF1, Lout);
        Lout = clamp16(mul(Lout, vAPF1) + rd(mLAPF1 - dAPF1));
        Rout = clamp16(Rout - mul(vAPF1, rd(mRAPF1 - dAPF1)));
        wr(mRAPF1, Rout);
        Rout = clamp16(mul(Rout, vAPF1) + rd(mRAPF1 - dAPF1));

        Lout = clamp16(Lout - mul(vAPF2, rd(mLAPF2 - dAPF2)));
        wr(mLAPF2, Lout);
        Lout = clamp16(mul(Lout, vAPF2) + rd(mLAPF2 - dAPF2));
        Rout = clamp16(Rout - mul(vAPF2, rd(mRAPF2 - dAPF2)));
        wr(mRAPF2, Rout);
        Rout = clamp16(mul(Rout, vAPF2) + rd(mRAPF2 - dAPF2));

        core.reverbX = core.reverbX + 1u >= size ? 0u : core.reverbX + 1u;
        core.revOutL = Lout;
        core.revOutR = Rout;
        outL = core.revPrevL;
        outR = core.revPrevR;
    }

    // Mixes frames in blocks: every playing voice over the block first
    // (into its core's dry / reverb sums), then the two cores sample by
    // sample (input, reverb, core 0 into core 1, master volume).
    void SoundMixer::render(int16_t *destination, uint32_t n, uint32_t streamFrames, bool guestClock, bool tracePcm)
    {
        int32_t sums[2][4][kBlock]; // per core: dry L, dry R, wet L, wet R
        int32_t left[kBlock], right[kBlock];
        const bool fadeIn = guestClock && streamFrames != 0 && m_streamGain < kStreamFadeFrames;
        int32_t gains[kBlock];
        if (fadeIn)
            for (uint32_t i = 0; i < streamFrames; ++i)
            {
                m_streamGain = std::min(m_streamGain + 1, kStreamFadeFrames);
                gains[i] = m_streamGain;
            }
        int32_t holdGain = m_streamGain;
        if (guestClock)
            m_streamGain = std::max(0, holdGain - static_cast<int32_t>(n - streamFrames));
        for (int c = 0; c < 2; ++c)
        {
            Core &core = m_cores[c];
            auto &lastSends = m_lastStreamSends[c];
            if (guestClock && streamFrames != 0)
                lastSends.fill(0);
            for (auto &sum : sums[c])
                std::fill(sum, sum + n, 0);
            for (int v = 0; v < 24; ++v)
            {
                Voice &voice = m_voices[c * 24 + v];
                if (voice.phase == Phase::Off)
                    continue;
                const uint32_t bit = 1u << v;
                const bool stream = guestClock && (m_streamVoices[c] & bit);
                const uint32_t count = stream ? streamFrames : n;
                if (count == 0)
                    continue;
                mixVoice(voice, left, right, count);
                if (stream)
                {
                    lastSends[0] += (core.dryL & bit) ? left[count - 1] : 0;
                    lastSends[1] += (core.dryR & bit) ? right[count - 1] : 0;
                    lastSends[2] += (core.wetL & bit) ? left[count - 1] : 0;
                    lastSends[3] += (core.wetR & bit) ? right[count - 1] : 0;
                    if (fadeIn)
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            left[i] = left[i] * gains[i] / kStreamFadeFrames;
                            right[i] = right[i] * gains[i] / kStreamFadeFrames;
                        }
                }
                if (core.dryL & bit)
                    for (uint32_t i = 0; i < count; ++i)
                        sums[c][0][i] += left[i];
                if (core.dryR & bit)
                    for (uint32_t i = 0; i < count; ++i)
                        sums[c][1][i] += right[i];
                if (core.wetL & bit)
                    for (uint32_t i = 0; i < count; ++i)
                        sums[c][2][i] += left[i];
                if (core.wetR & bit)
                    for (uint32_t i = 0; i < count; ++i)
                        sums[c][3][i] += right[i];
            }
            // Fade the last stream sample toward silence without advancing
            // the guest stream cursor. One-shots stay on the host clock.
            if (guestClock)
                for (int lane = 0; lane < 4; ++lane)
                    for (uint32_t i = streamFrames; i < n && i - streamFrames < static_cast<uint32_t>(holdGain); ++i)
                        sums[c][lane][i] += lastSends[lane] * (holdGain - 1 - static_cast<int32_t>(i - streamFrames)) / kStreamFadeFrames;
        }
        for (uint32_t i = 0; i < n; ++i)
        {
            int32_t externalL = 0, externalR = 0; // core 0's output feeds core 1
            for (int c = 0; c < 2; ++c)
            {
                Core &core = m_cores[c];
                int32_t inputL = 0, inputR = 0;
                if (!core.input.empty())
                {
                    const auto frame = core.input.front();
                    core.input.pop_front();
                    inputL = (frame[0] * core.inputL) >> 15;
                    inputR = (frame[1] * core.inputR) >> 15;
                    if (tracePcm)
                    {
                        // Count per-core input, after input gain and before dry/reverb mixing.
                        ++m_streamStats.pcmSuppliedCoreFrames;
                        if ((inputL != 0 && (core.routing & 0x0a0u)) || (inputR != 0 && (core.routing & 0x050u)))
                            ++m_streamStats.pcmRoutedNonzeroCoreFrames;
                    }
                    if (m_inputRefill && core.input.size() == 256u)
                        m_inputRefill(c);
                }
                const int32_t extL = c == 1 ? (externalL * core.externalL) >> 15 : 0;
                const int32_t extR = c == 1 ? (externalR * core.externalR) >> 15 : 0;
                const uint16_t r = core.routing;
                // Dry: 0x800/0x400 voices, 0x80/0x40 input, 0x8/0x4 external.
                int32_t mixL = 0, mixR = 0;
                if (r & 0x800u) mixL += sums[c][0][i];
                if (r & 0x400u) mixR += sums[c][1][i];
                if (r & 0x080u) mixL += inputL;
                if (r & 0x040u) mixR += inputR;
                if (r & 0x008u) mixL += extL;
                if (r & 0x004u) mixR += extR;
                // Reverb: 0x200/0x100 voices, 0x20/0x10 input, 0x2/0x1 external.
                int32_t revL = 0, revR = 0;
                if (r & 0x200u) revL += sums[c][2][i];
                if (r & 0x100u) revR += sums[c][3][i];
                if (r & 0x020u) revL += inputL;
                if (r & 0x010u) revR += inputR;
                if (r & 0x002u) revL += extL;
                if (r & 0x001u) revR += extR;
                int32_t reverbL = 0, reverbR = 0;
                reverb(core, clamp16(revL), clamp16(revR), reverbL, reverbR);
                mixL += (reverbL * core.reverbL) >> 15;
                mixR += (reverbR * core.reverbR) >> 15;
                externalL = clamp16((mixL * core.masterL) >> 15);
                externalR = clamp16((mixR * core.masterR) >> 15);
            }
            destination[i * 2u] = static_cast<int16_t>(externalL);
            destination[i * 2u + 1u] = static_cast<int16_t>(externalR);
        }
    }

    void SoundMixer::pushOutput(const int16_t *frames, size_t count)
    {
        // PS2X_SPU2_WAV=<file>: raw 48 kHz stereo s16le capture of the mix.
        static FILE *wav = []() -> FILE *
        {
            const char *path = std::getenv("PS2X_SPU2_WAV");
            return path ? std::fopen(path, "wb") : nullptr;
        }();
        if (wav)
            std::fwrite(frames, sizeof(int16_t) * 2u, count, wav);
        if (pullMode())
            return;
        for (size_t i = 0; i < count; ++i)
        {
            const size_t write = m_ringWrite.load(std::memory_order_relaxed);
            const size_t read = m_ringRead.load(std::memory_order_acquire);
            if (write - read >= kRingFrames)
                return; // host is not draining; drop
            const size_t slot = (write % kRingFrames) * 2u;
            m_ring[slot] = frames[i * 2u];
            m_ring[slot + 1u] = frames[i * 2u + 1u];
            m_ringWrite.store(write + 1u, std::memory_order_release);
        }
    }

    void SoundMixer::advanceTo(uint64_t iopCycle)
    {
        if (pullMode())
        {
            if (guestStreamClock())
                m_streamIopCycle.store(iopCycle, std::memory_order_relaxed);
            return;
        }
        auto lock = hold();
        if (!m_cycleValid)
        {
            m_cycle = iopCycle;
            m_cycleValid = true;
            return;
        }
        // Never more than ~1/4 s at once (e.g. after a long stall).
        if (iopCycle > m_cycle + CyclesPerSample * 12000u)
            m_cycle = iopCycle - CyclesPerSample * 12000u;
        if (iopCycle < m_cycle + CyclesPerSample)
            return;
        const uint64_t frames = (iopCycle - m_cycle) / CyclesPerSample;
        m_cycle += frames * CyclesPerSample;
        int16_t buffer[kBlock * 2u];
        for (uint64_t done = 0; done < frames;)
        {
            const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(frames - done, kBlock));
            render(buffer, n, n);
            pushOutput(buffer, n);
            done += n;
        }
    }

    size_t SoundMixer::readOutput(int16_t *destination, size_t frames, AudioDeviceTiming timing, Clock::time_point requestTime)
    {
        if (pullMode())
        {
            const bool guestClock = guestStreamClock();
            const bool trace = streamStats();
            // A block at a time: the game thread's driver calls wait at most one block.
            for (size_t done = 0; done < frames;)
            {
                const uint32_t n = static_cast<uint32_t>(std::min<size_t>(frames - done, kBlock));
                auto lock = hold();
                if (timing != AudioDeviceTiming::Disabled && done == 0u)
                    recordDeviceRequest(frames, requestTime);
                const bool active = (m_streamVoices[0] | m_streamVoices[1]) != 0u;
                const size_t burstFrames = timing == AudioDeviceTiming::RetainBurstCredit ? m_deviceClock.continuousFrames : 0u;
                const uint32_t streamFrames = guestClock && active
                    ? streamBudget(n, burstFrames, trace) : n;
                if (trace && done == 0u)
                    recordStreamRequest(frames);
                render(destination + done * 2u, n, streamFrames, guestClock && active, trace);
                pushOutput(destination + done * 2u, n);
                done += n;
                if (trace)
                {
                    if (active)
                    {
                        m_streamStats.mixedFrames += streamFrames;
                        m_streamStats.heldFrames += n - streamFrames;
                    }
                    if (done == frames)
                        reportStreamStats();
                }
            }
            return frames;
        }
        const size_t read = m_ringRead.load(std::memory_order_relaxed);
        const size_t write = m_ringWrite.load(std::memory_order_acquire);
        // Keep ~40 ms queued before (re)starting playback so producer jitter
        // does not turn into crackles.
        constexpr size_t kPrebufferFrames = 2048u;
        if (!m_outputStarted)
        {
            if (write - read < kPrebufferFrames)
                return 0;
            m_outputStarted = true;
        }
        if (write - read < frames)
            m_outputStarted = false;
        const size_t available = std::min(frames, write - read);
        for (size_t i = 0; i < available; ++i)
        {
            const size_t slot = ((read + i) % kRingFrames) * 2u;
            destination[i * 2u] = m_ring[slot];
            destination[i * 2u + 1u] = m_ring[slot + 1u];
        }
        m_ringRead.store(read + available, std::memory_order_release);
        return available;
    }
}

namespace ps2x::iop::detail
{
    bool SoundMixer::captureStateLocked(std::vector<uint8_t> &out, std::string &error) const
    {
        ps2state::Writer w(out, error);
        w.pod(uint32_t{0x31584D53}); w.vector(m_ram); w.pod(m_voices);
        for (const auto &core : m_cores)
        {
            w.pod(core.dryL);
            w.pod(core.dryR);
            w.pod(core.wetL);
            w.pod(core.wetR);
            w.pod(core.routing);
            w.pod(core.masterRawL);
            w.pod(core.masterRawR);
            w.pod(core.masterL);
            w.pod(core.masterR);
            w.pod(core.reverbL);
            w.pod(core.reverbR);
            w.pod(core.externalL);
            w.pod(core.externalR);
            w.pod(core.inputL);
            w.pod(core.inputR);
            w.pod(core.reverbOn);
            w.pod(core.revAddr);
            w.pod(core.revVol);
            w.pod(core.esa);
            w.pod(core.eea);
            w.pod(core.reverbX);
            w.pod(core.reverbOdd);
            w.pod(core.revInL);
            w.pod(core.revInR);
            w.pod(core.revOutL);
            w.pod(core.revOutR);
            w.pod(core.revPrevL);
            w.pod(core.revPrevR);
            w.vector(std::vector<std::array<int16_t, 2>>(core.input.begin(), core.input.end()), 65536);
        }
        w.pod(m_cycle); w.pod(m_cycleValid);
        return w.finish();
    }
    bool SoundMixer::captureState(std::vector<uint8_t> &out, std::string &error) const
    { std::lock_guard<std::mutex> lock(m_lock); return captureStateLocked(out, error); }

    bool SoundMixer::decodeStateLocked(const std::vector<uint8_t> &blob, bool apply, std::string &error)
    {
        SoundMixer saved;
        ps2state::Reader r(blob, error);
        uint32_t magic = 0;
        r.pod(magic); r.vector(saved.m_ram, kRamWords); r.pod(saved.m_voices);
        for (auto &core : saved.m_cores)
        {
            r.pod(core.dryL);
            r.pod(core.dryR);
            r.pod(core.wetL);
            r.pod(core.wetR);
            r.pod(core.routing);
            r.pod(core.masterRawL);
            r.pod(core.masterRawR);
            r.pod(core.masterL);
            r.pod(core.masterR);
            r.pod(core.reverbL);
            r.pod(core.reverbR);
            r.pod(core.externalL);
            r.pod(core.externalR);
            r.pod(core.inputL);
            r.pod(core.inputR);
            r.pod(core.reverbOn);
            r.pod(core.revAddr);
            r.pod(core.revVol);
            r.pod(core.esa);
            r.pod(core.eea);
            r.pod(core.reverbX);
            r.pod(core.reverbOdd);
            r.pod(core.revInL);
            r.pod(core.revInR);
            r.pod(core.revOutL);
            r.pod(core.revOutR);
            r.pod(core.revPrevL);
            r.pod(core.revPrevR);
            std::vector<std::array<int16_t, 2>> input;
            r.vector(input, 65536); core.input.assign(input.begin(), input.end());
            if (core.esa >= kRamWords || core.eea >= kRamWords || core.reverbX >= kRamWords)
            { error = "Invalid audio reverb state."; return false; }
        }
        r.pod(saved.m_cycle); r.pod(saved.m_cycleValid);
        if (!r.finish() || magic != 0x31584D53 || saved.m_ram.size() != kRamWords)
        { error = "Invalid audio mixer state."; return false; }
        for (const auto &v : saved.m_voices)
            if (static_cast<uint8_t>(v.phase) > static_cast<uint8_t>(Phase::Release) ||
                v.start >= kRamWords || v.loop >= kRamWords || v.next >= kRamWords ||
                v.blockIndex > 28 || v.pitch > 0x3fff)
            { error = "Invalid audio voice state."; return false; }
        if (apply)
        {
            m_ram.swap(saved.m_ram); m_voices = saved.m_voices; m_cores.swap(saved.m_cores);
            m_cycle = saved.m_cycle; m_cycleValid = saved.m_cycleValid;
            // Discard host output belonging to the abandoned timeline. The audio
            // callback holds m_lock too, so it cannot race this cursor reset.
            m_ringRead.store(0); m_ringWrite.store(0); m_outputStarted = false;
            resetStreamClock();
        }
        return true;
    }
    bool SoundMixer::validateState(const std::vector<uint8_t> &blob, std::string &error) const
    { return const_cast<SoundMixer *>(this)->decodeStateLocked(blob, false, error); }
    bool SoundMixer::restoreState(const std::vector<uint8_t> &blob, std::string &error)
    { std::lock_guard<std::mutex> lock(m_lock); return decodeStateLocked(blob, true, error); }
}
