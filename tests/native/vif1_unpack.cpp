#include "runtime/ps2_memory.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string_view>
#include <vector>

namespace
{
    using Vector = std::array<uint32_t, 4>;
    using VuMemory = std::array<Vector, PS2_VU1_DATA_SIZE / sizeof(Vector)>;
    using Packet = std::vector<uint8_t>;

    constexpr uint16_t kEndMark = 0xCAFEu;

    template <typename T>
    void append(Packet &packet, T value)
    {
        const auto *bytes = reinterpret_cast<const uint8_t *>(&value);
        packet.insert(packet.end(), bytes, bytes + sizeof(value));
    }

    void command(Packet &packet, uint8_t opcode, uint16_t immediate, uint8_t num = 0u)
    {
        append(packet, (static_cast<uint32_t>(opcode) << 24u) |
                           (static_cast<uint32_t>(num) << 16u) | immediate);
    }

    struct UnpackCase
    {
        const char *name;
        uint32_t vectorCount;
        Packet packet;
        VuMemory expected;
        Vector row{};
    };

    UnpackCase stridedSignedVectors(const VuMemory &initial)
    {
        UnpackCase test{"strided V3-16", 5u, {}, initial};
        command(test.packet, 0x01u, 0x0205u); // STCYCL: CL=5, WL=2.
        command(test.packet, 0x03u, 0x03FDu); // BASE
        command(test.packet, 0x02u, 0u);     // OFFSET: TOPS=BASE.
        command(test.packet, 0x05u, 0u);     // STMOD
        command(test.packet, 0x69u, 0x8001u, 5u); // V3-16, TOPS-relative.

        constexpr std::array<uint32_t, 5> addresses{1022u, 1023u, 3u, 4u, 8u};
        for (size_t i = 0; i < addresses.size(); ++i)
        {
            const auto first = static_cast<int16_t>(-1 - static_cast<int>(i));
            const auto second = static_cast<int16_t>(1024 + i);
            const auto third = static_cast<int16_t>(-32768 + static_cast<int>(i));
            append(test.packet, first);
            append(test.packet, second);
            append(test.packet, third);
            auto &dest = test.expected[addresses[i]];
            dest = {static_cast<uint32_t>(first), static_cast<uint32_t>(second),
                    static_cast<uint32_t>(third), dest[3]};
        }
        append(test.packet, uint16_t{0xFFFFu}); // Payload padding, consumed before MARK.
        command(test.packet, 0x07u, kEndMark);
        return test;
    }

    UnpackCase maskedFill(const VuMemory &initial)
    {
        UnpackCase test{"masked V2-8 fill", 7u, {}, initial};
        command(test.packet, 0x01u, 0x0401u); // STCYCL: CL=1, WL=4.
        command(test.packet, 0x05u, 2u);      // STMOD: add and update ROW.
        command(test.packet, 0x30u, 0u);     // STROW
        append(test.packet, Vector{10u, 20u, 30u, 40u});
        command(test.packet, 0x31u, 0u);     // STCOL
        append(test.packet, Vector{100u, 200u, 300u, 400u});
        command(test.packet, 0x20u, 0u);     // STMASK
        append(test.packet, uint32_t{0x36006C78u});
        command(test.packet, 0x76u, 0x43FDu, 7u); // Masked V2-8, unsigned.
        append(test.packet, std::array<uint8_t, 4>{0xFEu, 0x12u, 0x81u, 0x34u});
        command(test.packet, 0x07u, kEndMark);

        test.expected[1021] = {264u, 100u, initial[1021][2], 40u};
        test.expected[1022] = {264u, initial[1022][1], 200u, 40u};
        test.expected[1023] = {264u, 20u, 30u, 40u};
        test.expected[0] = {400u, 20u, initial[0][2], 40u};
        test.expected[1] = {393u, 100u, initial[1][2], 40u};
        test.expected[2] = {393u, initial[2][1], 200u, 40u};
        test.expected[3] = {393u, 20u, 30u, 40u};
        test.row = {393u, 20u, 30u, 40u};
        return test;
    }

    UnpackCase packedVectors(const VuMemory &initial)
    {
        UnpackCase test{"256 packed V4-5 vectors", 256u, {}, initial};
        command(test.packet, 0x01u, 0u); // STCYCL: zero fields use a cycle of one.
        command(test.packet, 0x05u, 1u); // STMOD: V4-5 ignores the row addition.
        command(test.packet, 0x30u, 0u); // STROW
        test.row = {100u, 200u, 300u, 400u};
        append(test.packet, test.row);
        command(test.packet, 0x6Fu, 900u); // V4-5, NUM=0 means 256 writes.
        for (uint32_t i = 0; i < test.vectorCount; ++i)
        {
            const Vector color{i & 31u, (i >> 3u) & 31u, 31u - (i & 31u), i & 1u};
            append(test.packet, static_cast<uint16_t>(color[0] | (color[1] << 5u) |
                                                      (color[2] << 10u) | (color[3] << 15u)));
            test.expected[(900u + i) % test.expected.size()] = color;
        }
        command(test.packet, 0x07u, kEndMark);
        return test;
    }

    bool check(PS2Memory &memory, const UnpackCase &test)
    {
        for (size_t i = 0; i < test.expected.size(); ++i)
        {
            if (std::memcmp(memory.getVU1Data() + i * sizeof(Vector), test.expected[i].data(), sizeof(Vector)) != 0)
            {
                std::cerr << test.name << " mismatches VU1 vector " << i << '\n';
                return false;
            }
        }
        if (!std::equal(test.row.begin(), test.row.end(), memory.vif1_regs.row))
        {
            std::cerr << test.name << " mismatches the final ROW register\n";
            return false;
        }
        if (memory.vif1_regs.mark != kEndMark)
        {
            std::cerr << test.name << " did not reach MARK after the UNPACK payload\n";
            return false;
        }
        return true;
    }
}

int main(int argc, char **argv)
{
    const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--bench";
    if (argc != 1 && !benchmark)
        return 2;

    PS2Memory memory;
    if (!memory.initialize())
    {
        std::cerr << "Could not initialize PS2 memory\n";
        return 1;
    }

    VuMemory initial;
    for (uint32_t i = 0; i < initial.size(); ++i)
        initial[i] = {i, 0x10000u + i, 0x20000u + i, 0x30000u + i};
    const std::array tests{stridedSignedVectors(initial), maskedFill(initial), packedVectors(initial)};
    for (const UnpackCase &test : tests)
    {
        std::memcpy(memory.getVU1Data(), initial.data(), PS2_VU1_DATA_SIZE);
        memory.vif1_regs = {};
        const auto size = static_cast<uint32_t>(test.packet.size());
        memory.processVIF1Data(test.packet.data(), size);
        if (!check(memory, test))
            return 1;

        if (benchmark)
        {
            constexpr uint32_t iterations = 100'000u;
            const auto start = std::chrono::steady_clock::now();
            for (uint32_t i = 0; i < iterations; ++i)
                memory.processVIF1Data(test.packet.data(), size);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (!check(memory, test))
                return 1;
            const double ns = std::chrono::duration<double, std::nano>(elapsed).count();
            std::cout << test.name << " ns/vector=" << ns / (iterations * test.vectorCount) << '\n';
        }
    }

    std::cout << "VIF1 UNPACK fixture passed\n";
    return 0;
}
