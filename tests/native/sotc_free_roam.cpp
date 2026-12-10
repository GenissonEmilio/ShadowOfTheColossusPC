#include "../../game/overrides/sotc_free_roam.h"

#include <cassert>
#include <vector>

int main()
{
    using namespace sotc_free_roam;
    constexpr uint32_t sheet = 0x0156B400u;
    constexpr uint32_t first = 0x0156A540u;
    constexpr uint32_t lastValidTable = PS2_RAM_SIZE - kBossCount * kRecordSize;
    std::vector<uint8_t> ram(PS2_RAM_SIZE);
    const auto put = [&](uint32_t address, uint32_t value) {
        std::memcpy(ram.data() + address, &value, sizeof(value));
    };
    const auto select = [&](uint32_t record, uint32_t boss) {
        return initialSelection(ram.data(), kInitialSelectionReturn, record, boss);
    };

    put(0x0134A38Cu, 0x3C020157u);
    put(0x0134A398u, 0x2442B400u); // Sign-extended lower immediate.
    put(sheet + 0x0Cu, kBossCount);
    put(sheet + 0x10u, first);
    for (uint32_t boss = 1; boss <= kBossCount; ++boss)
    {
        const auto selection = select(first, boss);
        assert(!selection.error && selection.target == first + (boss - 1u) * kRecordSize);
    }

    // Calls from other game flows and title-screen demos pass through.
    const auto otherCaller = initialSelection(nullptr, kInitialSelectionReturn + 4u, first, 3u);
    assert(!otherCaller.error && !otherCaller.target);
    put(kAttractMode, 1u);
    const auto attractMode = select(first + kRecordSize, 3u);
    assert(!attractMode.error && !attractMode.target);
    put(kAttractMode, 0u);

    const auto wrongRecord = select(first + kRecordSize, 3u);
    assert(wrongRecord.error && !wrongRecord.target);
    const auto missingRam = initialSelection(nullptr, kInitialSelectionReturn, first, 3u);
    assert(missingRam.error && !missingRam.target);

    put(sheet + 0x10u, lastValidTable);
    const auto last = select(lastValidTable, kBossCount);
    assert(!last.error && last.target == PS2_RAM_SIZE - kRecordSize);
    for (uint32_t invalid : {0u, first + 2u, lastValidTable + 4u})
    {
        put(sheet + 0x10u, invalid);
        const auto selection = select(first, 3u);
        assert(selection.error && !selection.target);
    }
    put(sheet + 0x10u, first);
    put(sheet + 0x0Cu, kBossCount - 1u);
    const auto wrongCount = select(first, 3u);
    assert(wrongCount.error && !wrongCount.target);
    put(sheet + 0x0Cu, kBossCount);
    put(0x0134A398u, 0x2443B400u);
    const auto invalidRelocation = select(first, 3u);
    assert(invalidRelocation.error && !invalidRelocation.target);
}
