#pragma once

namespace temple_probe {

constexpr uint32_t kHeapAlloc = 0x001ADDC0u;
constexpr uint32_t kSpareHeap = 0x00080000u;
constexpr uint32_t kSpareLimit = 0x000FFFF0u;
constexpr uint32_t kSpareBlock = kSpareHeap + 0x80u;
inline PS2Runtime::RecompiledFunction originalAlloc;

void putHeapWord(uint8_t *ram, uint32_t address, uint32_t value)
{
    std::memcpy(ram + address, &value, sizeof(value));
}

bool prepareSpareHeap(uint8_t *ram)
{
    constexpr uint32_t tables = kSpareHeap + 12u;
    constexpr uint32_t firstWords = (kSpareLimit - kSpareBlock - 0x20u) / 4u;
    constexpr uint32_t classIndex = 8u; // 255 units of 2 KiB.
    if (sotc_free_roam::word(ram, kSpareHeap) == tables / 4u)
        return true;
    const auto occupied = std::find_if(ram + kSpareHeap, ram + kSpareLimit, [](uint8_t byte) { return byte != 0; });
    if (occupied != ram + kSpareLimit) {
        static bool reported = false;
        if (!reported)
        {
            reported = true;
            std::fprintf(stderr, "[spare-heap] occupied guest region at %08x\n", static_cast<unsigned>(occupied - ram));
        }
        return false;
    }
    putHeapWord(ram, kSpareHeap, tables / 4u);
    putHeapWord(ram, kSpareHeap + 4u, 12);
    putHeapWord(ram, kSpareHeap + 8u, kSpareBlock / 4u);
    putHeapWord(ram, tables + 8u * classIndex, kSpareBlock);
    putHeapWord(ram, tables + 8u * classIndex + 4u, kSpareBlock);
    putHeapWord(ram, kSpareBlock, firstWords); // low owner byte is zero.
    putHeapWord(ram, kSpareBlock + 8u, ((kSpareHeap / 4u) >> 16) << 24);
    std::fprintf(stderr, "[spare-heap] initialized %08x-%08x\n", kSpareHeap, kSpareLimit);
    return true;
}

void allocWithSpareHeap(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t heap = GPR_U32(ctx, 4), bytes = GPR_U32(ctx, 5);
    const uint32_t alignment = GPR_U32(ctx, 6), owner = GPR_U32(ctx, 7);
    const uint32_t returnPC = GPR_U32(ctx, 31);
    const auto run = [&](uint32_t from) {
        SET_GPR_U32(ctx, 4, from);
        SET_GPR_U32(ctx, 5, bytes);
        SET_GPR_U32(ctx, 6, alignment);
        SET_GPR_U32(ctx, 7, owner);
        ctx->pc = kHeapAlloc;
        originalAlloc(ram, ctx, runtime);
    };
    const bool encounter = returnPC == 0x001B01C4u && stageRow &&
                           heap == sotc_free_roam::word(ram, 0x001E0BF4u) &&
                           bytes && bytes <= kSpareLimit - kSpareBlock - 64u;
    static const bool bare = std::getenv("SOTC_PRIVATE_BARE_POOL") != nullptr;
    static const bool streamTextures = bare || std::getenv("SOTC_PRIVATE_STREAM_TEXTURES");
    const bool loading = sotc_free_roam::inRam(requestStatus, 4u) &&
                         sotc_free_roam::word(ram, requestStatus) == 0xDEAEu;
    const bool preferSpare = encounter && loading &&
        ((streamTextures && owner == 0x010FCBECu && bytes == 8720u) ||
         (bare && owner == 0x010FC8A4u && bytes < 40000u) ||
         (bare && owner == 0x010FCD54u && (bytes == 196808u || bytes == 8840u || bytes == 8328u ||
                                           bytes == 4904u || bytes == 4104u || bytes == 3544u)));
    if (preferSpare && prepareSpareHeap(ram)) {
        run(kSpareHeap);
        std::fprintf(stderr, "[spare-heap] staged owner=%08x size=%u result=%08x\n",
                     owner, bytes, GPR_U32(ctx, 2));
        if (GPR_U32(ctx, 2) || ctx->pc != returnPC)
            return;
    }

    if (preferSpare)
        run(heap);
    else
        originalAlloc(ram, ctx, runtime);
    if (!encounter || GPR_U32(ctx, 2) || ctx->pc != returnPC ||
        (owner != 0x0112066Cu && owner != 0x01101854u && owner != 0x01101D94u &&
         !(owner == 0x010FC8A4u && bytes == 133124u)) ||
        !prepareSpareHeap(ram))
        return;

    run(kSpareHeap);
    std::fprintf(stderr, "[spare-heap] owner=%08x size=%u result=%08x\n",
                 owner, bytes, GPR_U32(ctx, 2));
}

} // namespace temple_probe
