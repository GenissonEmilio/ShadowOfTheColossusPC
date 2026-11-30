#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    using Bits = std::array<uint32_t, 4>;
    using Lanes = std::array<float, 4>;

    constexpr uint32_t kNop = 0x000002FFu;
    constexpr uint32_t kEnd = 0x40000000u;
    constexpr uint8_t kAllLanes = 0xFu;

    void check(bool ok, const char *message)
    {
        if (!ok)
        {
            std::cerr << message << '\n';
            std::exit(1);
        }
    }

    uint32_t upper(uint32_t opcode, uint32_t mask, uint32_t ft, uint32_t fs, uint32_t fd)
    {
        return (mask << 21) | (ft << 16) | (fs << 11) | (fd << 6) | opcode;
    }

    void pair(PS2Memory &memory, uint32_t address, uint32_t upperCode, uint32_t lowerCode = 0u)
    {
        const std::array words{lowerCode, upperCode};
        std::memcpy(memory.getVU1Code() + address, words.data(), sizeof(words));
    }

    void setBits(float *lanes, const Bits &bits)
    {
        std::memcpy(lanes, bits.data(), sizeof(bits));
    }

    bool matchesBits(const float *lanes, const Bits &bits)
    {
        return std::memcmp(lanes, bits.data(), sizeof(bits)) == 0;
    }

    void digest(uint64_t &hash, const uint8_t *data, size_t size)
    {
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ data[i]) * 1099511628211ull;
    }

    void digestVu(uint64_t &hash, const VU1Interpreter &vu, const PS2Memory &memory)
    {
        std::vector<uint8_t> snapshot;
        std::string error;
        const bool saved = vu.captureState(snapshot, error);
        check(saved, error.c_str());
        digest(hash, snapshot.data(), snapshot.size());
        digest(hash, memory.getVU1Data(), PS2_VU1_DATA_SIZE);
    }

    void checkRawResults(VU1Interpreter &vu)
    {
        // Arithmetic can clamp these values before writeback. Feed raw bits
        // through the writeback after a real program established liveness.
        check(!vu.m_stickyFlagsLive, "Raw writeback fixture requires nonsticky flags");
        constexpr Bits initialDest{0x40E00000u, 0xBF800000u, 0x40C00000u, 0x40400000u};
        constexpr std::array inputs{
            Bits{0u, 0x80000000u, 0x00000001u, 0x807FFFFFu},
            Bits{0x7F800000u, 0xFF800000u, 0x7FC12345u, 0xFF800001u},
            Bits{0x00800000u, 0x80800000u, 0x3F800000u, 0xBF800000u},
            Bits{0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F7FFFFEu, 0xFF7FFFFEu},
        };
        const auto compare = [&](const Bits &bits, bool allMasks = false)
        {
            const auto raw = std::bit_cast<Lanes>(bits);
            for (uint8_t mask = allMasks ? 0u : kAllLanes; mask <= kAllLanes; ++mask)
            {
                Bits expectedResult = bits;
                Bits expectedDest = initialDest;
                uint32_t expectedMac = 0u, currentStatus = 0u;
                for (size_t lane = 0; lane < raw.size(); ++lane)
                {
                    const uint32_t laneBit = 8u >> lane;
                    if ((mask & laneBit) == 0u)
                        continue;
                    uint32_t flags = 0u;
                    expectedResult[lane] = std::bit_cast<uint32_t>(vu.normalizeResult(raw[lane], flags));
                    expectedDest[lane] = expectedResult[lane];
                    if ((expectedResult[lane] & 0x7FFFFFFFu) == 0x7F7FFFFFu)
                        flags |= 8u;
                    for (uint32_t flag = 0u; flag < 4u; ++flag)
                        if (flags & (1u << flag))
                            expectedMac |= laneBit << (4u * flag);
                    currentStatus |= flags;
                }

                auto &state = vu.state();
                for (bool acc : {false, true})
                {
                    float *dest = acc ? state.acc : state.vf[3];
                    setBits(dest, initialDest);
                    auto result = raw;
                    const uint64_t issueCycle = state.cycles;
                    const uint32_t oldMac = state.mac, oldStatus = state.status;
                    if (acc)
                        vu.applyFmacDestAcc(result.data(), mask);
                    else
                        vu.applyFmacDest(dest, result.data(), mask);
                    check(matchesBits(dest, expectedDest) && matchesBits(result.data(), expectedResult),
                          "VF or ACC writeback and temporary must match the scalar result");
                    check(state.mac == oldMac && state.status == oldStatus && state.cycles == issueCycle,
                          "FMAC writeback must leave flags pending and preserve the issue cycle");

                    if (vu.m_macStatusFlagsLive)
                    {
                        vu.advanceTo(issueCycle + 3u);
                        check(state.mac == oldMac && state.status == oldStatus,
                              "Raw-result FMAC flags committed early");
                        vu.advanceOneCycle();
                        const uint32_t mac = mask ? expectedMac : oldMac;
                        const uint32_t status = mask ? (oldStatus & 0xFF0u) | currentStatus | (currentStatus << 6u) : oldStatus;
                        check(state.mac == mac && state.status == status && state.cycles == issueCycle + 4u,
                              "Raw-result FMAC flags must match scalar MAC and STATUS at cycle four");
                    }
                }
            }
        };
        for (const auto &bits : inputs)
            compare(bits, true);

        uint32_t randomBits = 0x3A7C5E19u;
        for (uint32_t sample = 0; sample < 65'536u; ++sample)
        {
            Bits bits{};
            for (uint32_t &lane : bits)
            {
                randomBits ^= randomBits << 13u;
                randomBits ^= randomBits >> 17u;
                randomBits ^= randomBits << 5u;
                lane = randomBits;
            }
            compare(bits);
        }
    }

    void checkFlagFreeProgram(uint64_t &hash)
    {
        PS2Memory memory;
        check(memory.initialize(), "Could not initialize PS2 memory");
        GS gs;
        std::vector<std::vector<uint8_t>> packets;
        memory.setGifPacketCallback([&](const uint8_t *data, uint32_t size) {
            packets.emplace_back(data, data + size);
        });

        const uint64_t gifTag = 1ull | (1ull << 15) | (2ull << 58); // one IMAGE qword, EOP
        std::memcpy(memory.getVU1Data(), &gifTag, sizeof(gifTag));
        pair(memory, 0, upper(0x2Au, kAllLanes, 2, 1, 3)); // MUL.xyzw VF3, VF1, VF2
        pair(memory, 8, upper(0x1BCu, kAllLanes, 2, 4, 0)); // MULAx.xyzw ACC, VF4, VF2x
        pair(memory, 16, upper(0x28u, 0xAu, 6, 3, 5)); // ADD.xz VF5, VF3, VF6
        pair(memory, 24, kNop, (1u << 25) | (0xFu << 21) | (5u << 11) | 1u); // SQ VF5, 1(VI0)
        pair(memory, 32, kNop, 0x80000EFCu); // XGKICK VI1
        pair(memory, 40, kNop | kEnd);
        pair(memory, 48, kNop);

        VU1Interpreter vu;
        auto &state = vu.state();
        setBits(state.vf[1], {0x7F7FFFFFu, 0x80800000u, 0x40000000u, 0x80000000u});
        setBits(state.vf[2], {0x40000000u, 0x3F000000u, 0xBF800000u, 0x3F800000u});
        setBits(state.vf[4], {0x7FC12345u, 0xFF800000u, 0x00000001u, 0x80000001u});
        setBits(state.vf[5], {0x40E00000u, 0xBF800000u, 0x40C00000u, 0x40400000u});
        setBits(state.vf[6], {0xFF7FFFFFu, 0x3F800000u, 0x40800000u, 0x3F800000u});

        uint8_t *code = memory.getVU1Code();
        uint8_t *data = memory.getVU1Data();
        vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 0, 3);
        check(!vu.m_macStatusFlagsLive && !vu.m_stickyFlagsLive, "The first image must take flag-free FMACs");
        check(state.pc == 16 && state.cycles == 3, "The dependent ADD must wait across the initial cycle budget");
        check(matchesBits(state.vf[3], {0x7F7FFFFFu, 0x80000000u, 0xC0000000u, 0x80000000u}),
              "Full VF result changed overflow, signed underflow, finite data or signed zero");
        check(matchesBits(state.acc, {0x7F7FFFFFu, 0xFF7FFFFFu, 0u, 0x80000000u}),
              "Full ACC result changed Inf, NaN or subnormal handling");
        digestVu(hash, vu, memory);

        vu.resume(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 64);
        const Bits expected{0u, 0xBF800000u, 0x40000000u, 0x40400000u};
        check(state.pc == 56 && state.cycles == 12, "FMAC/SQ/XGKICK issue and handoff cycles changed");
        check(matchesBits(state.vf[5], expected), "Partial ADD did not preserve the untouched lanes");
        check(std::memcmp(data + 16, expected.data(), sizeof(expected)) == 0, "SQ did not write the FMAC result");
        check(packets.size() == 1 && packets[0].size() == 32 && std::memcmp(packets[0].data(), data, 32) == 0,
              "XGKICK did not deliver the expected tag and FMAC payload");
        digest(hash, packets[0].data(), packets[0].size());
        digestVu(hash, vu, memory);
        checkRawResults(vu);
    }

    void checkFlagProgram(uint64_t &hash)
    {
        PS2Memory memory;
        check(memory.initialize(), "Could not initialize PS2 memory");
        GS gs;
        pair(memory, 0, upper(0x28u, kAllLanes, 2, 1, 3)); // ADD.xyzw VF3, VF1, VF2
        pair(memory, 8, kNop, (0x18u << 25) | (6u << 16) | (7u << 11)); // FMEQ VI6, VI7
        pair(memory, 16, kNop);
        pair(memory, 24, kNop);
        pair(memory, 32, kNop, (0x1Au << 25) | (4u << 16) | (5u << 11)); // FMAND VI4, VI5

        VU1Interpreter vu;
        auto &state = vu.state();
        setBits(state.vf[1], {0x3F800000u, 0x3F800000u, 0xC0400000u, 0x3F800000u});
        setBits(state.vf[2], {0xBF800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u});
        state.vi[5] = 0xFFFF;
        uint8_t *code = memory.getVU1Code();
        uint8_t *data = memory.getVU1Data();
        vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 0, 3);
        check(vu.m_macStatusFlagsLive && !vu.m_stickyFlagsLive && state.mac == 0 && state.vi[6] == 1,
              "Flag liveness and pre-commit flag visibility changed");
        digestVu(hash, vu, memory);
        vu.resume(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 2);
        check(state.mac == 0x28u && state.status == 0xC3u && state.vi[4] == 0x28,
              "Full-mask FMAC must still update live MAC and STATUS flags at cycle four");
        digestVu(hash, vu, memory);
        checkRawResults(vu);
    }

    void checkFlagConflictProgram(uint64_t &hash, bool acc)
    {
        PS2Memory memory;
        check(memory.initialize(), "Could not initialize PS2 memory");
        GS gs;
        const auto flagImmediate = [](uint32_t opcode, uint32_t it, uint32_t imm) {
            return (opcode << 25) | (it << 16) | ((imm & 0x800u) << 10) | (imm & 0x7FFu);
        };
        pair(memory, 0, upper(acc ? 0x1BCu : 0x28u, kAllLanes, 2, 1, acc ? 0 : 3),
             flagImmediate(0x15u, 0, 0xA80u)); // FSSET co-issued with full VF/ACC FMAC
        for (uint32_t address = 8; address < 32; address += 8)
            pair(memory, address, kNop);
        pair(memory, 32, kNop, flagImmediate(0x16u, 4, 0x3Fu)); // FSAND current flags only
        pair(memory, 40, kNop | kEnd);
        pair(memory, 48, kNop);
        VU1Interpreter vu;
        auto &state = vu.state();
        setBits(state.vf[1], {0x3F800000u, 0x3F800000u, 0xC0400000u, 0x3F800000u});
        setBits(state.vf[2], {0xBF800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u});
        state.vi[4] = 0xFFFF;
        uint8_t *code = memory.getVU1Code(), *data = memory.getVU1Data();
        vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 0, 1);
        check(vu.m_macStatusFlagsLive && !vu.m_stickyFlagsLive,
              "FSSET fixture must exercise live flags without sticky analysis");
        for (uint32_t cycle = 1; cycle <= 5; ++cycle)
        {
            check(state.cycles == cycle, "Single-cycle FMAC continuation budget changed");
            if (cycle < 4)
                check(state.mac == 0 && state.status == 0, "Flags committed before four cycles");
            else
                check(state.mac == (acc ? 0xD0u : 0x28u) && state.status == 0xA80u,
                      "FSSET must override STATUS while retaining the co-issued MAC result");
            if (cycle == 5)
                check(state.vi[4] == 0, "FSAND must read the committed current STATUS bits");
            digestVu(hash, vu, memory);
            if (cycle < 5)
                vu.resume(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 1);
        }
    }
}

int main()
{
    check(std::getenv("PS2X_VU1_EXACT") == nullptr, "Unset PS2X_VU1_EXACT for this fixture");
    uint64_t hash = 1469598103934665603ull;
    checkFlagFreeProgram(hash);
    checkFlagProgram(hash);
    checkFlagConflictProgram(hash, false);
    checkFlagConflictProgram(hash, true);
    std::cout << "VU1 normalization fixture passed, state/GIF digest " << std::hex << hash << '\n';
}
