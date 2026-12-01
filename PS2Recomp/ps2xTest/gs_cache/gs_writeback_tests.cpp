#include "gs_test_support.h"
#include "runtime/gs/ps2_gs_memory.h"

#include <algorithm>

using namespace GSTest;

namespace
{
    template<uint32_t Psm, auto WritePixel>
    void colorPageWriteback()
    {
        constexpr auto mode = static_cast<GSMem::PixelStorageMode>(Psm);
        constexpr auto extent = GSMem::PixelStorageTraits<mode>::PageExtent();
        constexpr uint32_t basePage = 507;
        constexpr uint32_t bufferWidth = 3;
        constexpr uint32_t row = 1;
        constexpr uint32_t sourceOffset = 3 * 4;
        constexpr uint32_t pitch = (2 * extent.x + 5) * 4;
        std::vector<uint8_t> scalar(kVramSize);
        uint32_t random = 0x89FD219Bu;
        const auto nextByte = [&random]() {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            return static_cast<uint8_t>(random);
        };
        std::generate(scalar.begin(), scalar.end(), nextByte);
        auto bulk = scalar;

        std::vector<uint8_t> pixels(pitch * extent.y);
        std::generate(pixels.begin(), pixels.end(), nextByte);
        for (uint32_t y = 0; y < extent.y; ++y)
            for (uint32_t x = 0; x < 2 * extent.x; ++x)
                pixels[y * pitch + sourceOffset + x * 4 + 3] = static_cast<uint8_t>(y * extent.x + x);

        for (uint32_t col : {1u, 2u})
        {
            const uint32_t rows = col == 1 ? extent.y : extent.y / 2 + 1;
            const uint8_t* source = pixels.data() + sourceOffset + (col - 1) * extent.x * 4;
            for (uint32_t y = 0; y < rows; ++y)
                for (uint32_t x = 0; x < extent.x; ++x)
                {
                    const uint8_t* p = source + y * pitch + x * 4;
                    const uint32_t alpha = std::min(255u, (uint32_t(p[3]) * 128u + 127u) / 255u);
                    uint32_t value = p[0] | (p[1] << 8) | (p[2] << 16) | (alpha << 24);
                    if constexpr (Psm == GS_PSM_CT16 || Psm == GS_PSM_CT16S)
                        value = (p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10) | (alpha >= 0x40 ? 0x8000u : 0u);
                    WritePixel(scalar.data(), basePage * 32, bufferWidth, col * extent.x + x, row * extent.y + y, value);
                }
            // Consecutive logical pages 511 and 512 straddle the end of VRAM.
            require(GSMem::WriteColorPageRgba8(bulk.data(), Psm, basePage + row * bufferWidth + col, source, pitch, rows),
                    "color page supports its GS storage mode");
        }
        require(bulk == scalar, "bulk writeback matches scalar VRAM including unused rows and CT24 alpha");

        require(!GSMem::WriteColorPageRgba8(bulk.data(), GS_PSM_Z32, 511u, pixels.data(), pitch, extent.y),
                "unsupported writeback mode selects scalar fallback");
        require(bulk == scalar, "unsupported format leaves VRAM untouched");
    }
}

int main(int argc, char** argv)
{
    GSMem::InitLookupTables();
    return run(argc, argv, {
        {"ct32", colorPageWriteback<GS_PSM_CT32, GSMem::WriteCT32>},
        {"ct24", colorPageWriteback<GS_PSM_CT24, GSMem::WriteCT24>},
        {"ct16", colorPageWriteback<GS_PSM_CT16, GSMem::WriteCT16>},
        {"ct16s", colorPageWriteback<GS_PSM_CT16S, GSMem::WriteCT16S>}
    });
}
