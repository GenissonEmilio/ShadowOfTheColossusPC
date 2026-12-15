#include "sotc_texture_mods.h"

#include <array>
#include <cassert>

namespace mods = sotc_texture_mods;

namespace
{
    void put32(std::vector<uint8_t> &bytes, size_t offset, uint32_t value)
    {
        for (unsigned i = 0; i < 4; ++i)
            bytes[offset + i] = uint8_t(value >> (8 * i));
    }

    std::vector<uint8_t> ddsHeader(uint32_t width, uint32_t height, const char *fourCC, uint32_t levels = 1)
    {
        std::vector<uint8_t> header(128);
        std::memcpy(header.data(), "DDS ", 4);
        put32(header, 4, 124);
        put32(header, 8, 0x81007u | (levels > 1 ? 0x20000u : 0u));
        put32(header, 12, height);
        put32(header, 16, width);
        put32(header, 28, levels);
        put32(header, 76, 32);
        put32(header, 80, 4);
        std::memcpy(header.data() + 84, fourCC, 4);
        put32(header, 108, 0x1000);
        return header;
    }

    template <size_t Size>
    void append(std::vector<uint8_t> &file, const std::array<uint8_t, Size> &pixels)
    {
        file.insert(file.end(), pixels.begin(), pixels.end());
    }

    void write(const mods::fs::path &path, const std::vector<uint8_t> &bytes)
    {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        output.close();
        assert(output);
    }

    using Color = std::array<uint8_t, 4>;

    bool hasColor(const mods::Texture &texture, size_t pixel, const Color &color)
    {
        return std::equal(color.begin(), color.end(), texture.pixels.begin() + pixel * 4);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const mods::fs::path folder = argv[1];
    constexpr uint64_t id = 0x0400123456789abcull;
    constexpr std::array<uint8_t, 16> guest{
        240, 0, 0, 128, 0, 80, 0, 0,
        240, 0, 0, 64, 0, 0, 100, 0,
    };
    mods::dump(folder, id, 2, 2, guest.data());
    const auto path = mods::texturePath(folder, id);
    assert(path.filename() == "0400123456789abc.png");
    assert(mods::fs::is_regular_file(path));
    mods::Texture texture;
    assert(mods::load(path, 1, 1, true, texture));
    assert(texture.width == 2 && texture.height == 2 && texture.levels == 2);
    assert(texture.pixels.size() == 20 && std::equal(guest.begin(), guest.end(), texture.pixels.begin()));
    assert(texture.pixels[16] == 240 && texture.pixels[17] == 0 &&
           texture.pixels[18] == 0 && texture.pixels[19] == 48);
    assert(!mods::load(path, 2, 1, true, texture));
    assert(!mods::load(folder / "missing.png", 1, 1, true, texture));
    assert(texture.pixels.size() == 20);
    assert(mods::load(path, 2, 2, false, texture));
    assert(texture.levels == 1 && texture.pixels.size() == 16);

    // Reject an unbounded IHDR before decoding any pixels.
    std::array<uint8_t, 24> header{};
    {
        std::ifstream input(path, std::ios::binary);
        input.read(reinterpret_cast<char *>(header.data()), header.size());
        assert(input);
    }
    header[16] = 0x7f;
    uint32_t width = 0, height = 0;
    assert(!mods::pngSize(header.data(), width, height));

    const auto ddsPath = mods::texturePath(folder, id, "dds");
    auto bc1 = ddsHeader(4, 4, "DXT1", 2);
    append(bc1, std::array<uint8_t, 8>{0, 0, 0, 0xf8, 0xe4, 0, 0, 0});
    append(bc1, std::array<uint8_t, 8>{0xe0, 0x07, 0, 0, 0, 0, 0, 0});
    write(ddsPath, bc1);
    assert(mods::loadReplacement(folder, id, 1, 1, false, texture));
    assert(texture.width == 2 && texture.levels == 1); // PNG takes precedence.

    // The Raylib exporter writes IHDR, IDAT, and IEND in that order.
    std::vector<uint8_t> validPng;
    {
        std::ifstream input(path, std::ios::binary);
        validPng.assign(std::istreambuf_iterator<char>(input), {});
        assert(validPng.size() > 45);
    }
    for (const size_t crcByte : {size_t{29}, validPng.size() - 13, validPng.size() - 1})
    {
        auto damaged = validPng;
        damaged[crcByte] ^= 1u;
        write(path, damaged);
        assert(!mods::load(path, 1, 1, false, texture));
        assert(texture.width == 2 && texture.levels == 1);
    }
    auto truncated = validPng;
    truncated.resize(truncated.size() - 4); // IEND without its CRC.
    write(path, truncated);
    assert(!mods::load(path, 1, 1, false, texture));
    assert(mods::loadReplacement(folder, id, 1, 1, false, texture));
    assert(texture.width == 4 && texture.levels == 1); // DDS fallback.
    write(path, validPng);

    assert(mods::loadDds(ddsPath, 2, 2, true, texture));
    assert(texture.width == 4 && texture.height == 4 && texture.levels == 3);
    assert(texture.pixels.size() == (16 + 4 + 1) * 4);
    assert(hasColor(texture, 0, {0, 0, 0, 128}));
    assert(hasColor(texture, 1, {255, 0, 0, 128}));
    assert(hasColor(texture, 2, {127, 0, 0, 128}));
    assert(hasColor(texture, 3, {0, 0, 0, 0}));
    assert(hasColor(texture, 16, {0, 255, 0, 128})); // Authored second level.
    assert(hasColor(texture, 20, {0, 255, 0, 128})); // Derived from the authored level.
    assert(!mods::loadDds(ddsPath, 2, 1, true, texture));
    assert(texture.width == 4 && texture.levels == 3);

    constexpr uint64_t ddsOnlyId = id + 1;
    const auto ddsOnlyPath = mods::texturePath(folder, ddsOnlyId, "dds");
    write(mods::texturePath(folder, ddsOnlyId), {1, 2, 3});
    auto bc2 = ddsHeader(4, 4, "DXT3");
    append(bc2, std::array<uint8_t, 16>{0xf4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xf8, 0x03, 0, 0, 0});
    write(ddsOnlyPath, bc2);
    assert(mods::loadReplacement(folder, ddsOnlyId, 1, 1, false, texture));
    assert(texture.levels == 1 && texture.pixels.size() == 64);
    assert(hasColor(texture, 0, {170, 0, 0, 34}));
    assert(hasColor(texture, 1, {0, 0, 0, 128}));

    auto bc3 = ddsHeader(5, 3, "DX10");
    bc3.resize(148);
    put32(bc3, 128, 78); // BC3_UNORM_SRGB
    put32(bc3, 132, 3); // Texture2D
    put32(bc3, 140, 1); // One texture
    put32(bc3, 144, 1); // Straight alpha
    append(bc3, std::array<uint8_t, 16>{255, 0, 2, 0, 0, 0, 0, 0, 0xe0, 0x07, 0, 0, 0, 0, 0, 0});
    append(bc3, std::array<uint8_t, 16>{16, 240, 0x3e, 0, 0, 7, 0, 0, 0x1f, 0, 0, 0, 0, 0, 0, 0});
    write(ddsOnlyPath, bc3);
    assert(mods::loadDds(ddsOnlyPath, 5, 3, false, texture));
    assert(texture.width == 5 && texture.height == 3 && texture.pixels.size() == 60);
    assert(hasColor(texture, 0, {0, 255, 0, 109})); // Eight-entry alpha palette.
    assert(hasColor(texture, 4, {0, 0, 255, 0}));
    assert(hasColor(texture, 14, {0, 0, 255, 128})); // Alpha lookup at pixel 8 of clipped block.

    bc3.pop_back();
    write(ddsOnlyPath, bc3);
    assert(!mods::loadReplacement(folder, ddsOnlyId, 5, 3, false, texture));
    assert(texture.width == 5 && texture.pixels.size() == 60); // Caller can retain the original.
    put32(bc2, 16, 4097);
    write(ddsOnlyPath, bc2);
    assert(!mods::loadDds(ddsOnlyPath, 4097, 4, false, texture));
    put32(bc1, 28, 10);
    write(ddsOnlyPath, bc1);
    assert(!mods::loadDds(ddsOnlyPath, 4, 4, false, texture));
    bc3.push_back(0);
    put32(bc3, 140, 2);
    write(ddsOnlyPath, bc3);
    assert(!mods::loadDds(ddsOnlyPath, 5, 3, false, texture));

    const auto mappedFolder = mods::fs::absolute(folder / "pack");
    assert(mods::fs::create_directory(mappedFolder));
    const mods::fs::path pngRelative(u8"Textura edição.PNG");
    const mods::fs::path ddsRelative("replacement.DdS");
    assert(mods::fs::copy_file(path, mappedFolder / pngRelative));
    assert(mods::fs::copy_file(ddsPath, mappedFolder / ddsRelative));
    const auto mapPath = mods::fs::absolute(folder / "pcsx2.map");
    const auto writeMap = [&mapPath](std::u8string_view text) {
        std::ofstream stream(mapPath, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char *>(text.data()), text.size());
        stream.close();
        assert(stream);
    };
    writeMap(u8"SOTC_TEXTURE_MAP_V1\n0400123456789abc\tTextura edição.PNG\n0400123456789ABC\treplacement.DdS\n");
    const auto map = mods::readReplacementMap(mapPath);
    assert(map && map->size() == 1 && map->count(id) && !map->count(ddsOnlyId));
    assert(map->at(id).png == pngRelative && map->at(id).dds == ddsRelative);
    assert(mods::load(mods::mappedImage(mappedFolder, map->at(id).png), 2, 2, false, texture));
    assert(mods::loadDds(mods::mappedImage(mappedFolder, map->at(id).dds), 2, 2, true, texture));
    assert(mods::load(mods::mappedImage(mappedFolder, map->at(id).png), 2, 2, false, texture, true));
    assert(hasColor(texture, 0, {240, 0, 0, 255}));
    assert(hasColor(texture, 2, {240, 0, 0, 128}));
    assert(mods::loadDds(mods::mappedImage(mappedFolder, map->at(id).dds), 2, 2, true, texture, true));
    assert(hasColor(texture, 0, {0, 0, 0, 255}));
    assert(hasColor(texture, 3, {0, 0, 0, 0}));
    assert(hasColor(texture, 16, {0, 255, 0, 255}));

    std::array<uint8_t, 6> opaquePixels{16, 32, 64, 80, 96, 112};
    Image opaqueImage{opaquePixels.data(), 2, 1, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8};
    int opaqueSize = 0;
    std::unique_ptr<unsigned char, decltype(&MemFree)> opaqueEncoded(
        ExportImageToMemory(opaqueImage, ".png", &opaqueSize), MemFree);
    assert(opaqueEncoded && opaqueSize > 33 && opaqueEncoded.get()[25] == 2);
    const auto opaquePath = mappedFolder / "opaque.png";
    auto rgbPng = std::vector<uint8_t>(opaqueEncoded.get(), opaqueEncoded.get() + opaqueSize);
    write(opaquePath, rgbPng);
    assert(mods::load(opaquePath, 2, 1, false, texture, true));
    assert(hasColor(texture, 0, {16, 32, 64, 128}));
    assert(hasColor(texture, 1, {80, 96, 112, 128}));

    // Make the first RGB color transparent by adding tRNS after IHDR.
    constexpr std::array<uint8_t, 18> transparency{
        0, 0, 0, 6, 't', 'R', 'N', 'S', 0, 16, 0, 32, 0, 64, 0x40, 0xd7, 0x97, 0x63,
    };
    rgbPng.insert(rgbPng.begin() + 33, transparency.begin(), transparency.end());
    write(opaquePath, rgbPng);
    for (bool gsAlpha : {false, true})
    {
        assert(mods::load(opaquePath, 2, 1, true, texture, gsAlpha));
        assert(texture.levels == 2);
        assert(hasColor(texture, 0, {16, 32, 64, 0}));
        assert(hasColor(texture, 1, {80, 96, 112, 128}));
        assert(hasColor(texture, 2, {80, 96, 112, 64}));
    }
    rgbPng[33 + transparency.size() - 1] ^= 1u; // Ancillary chunk CRC.
    write(opaquePath, rgbPng);
    assert(!mods::load(opaquePath, 2, 1, true, texture, true));
    assert(mods::mappedImage(mappedFolder, "missing.png").empty());

    for (const auto invalid : {u8"../outside.png", u8"nested/../outside.png", u8"nested//path.png",
                               u8"/absolute.png", u8"C:\\absolute.png", u8"file.png:stream", u8"bad\xff.png"})
    {
        std::u8string row = u8"SOTC_TEXTURE_MAP_V1\n0400123456789abc\t";
        row += invalid;
        writeMap(row);
        assert(!mods::readReplacementMap(mapPath));
    }
    writeMap(u8"SOTC_TEXTURE_MAP_V1\n0400123456789abc\tone.png\n0400123456789abc\ttwo.PNG\n");
    assert(!mods::readReplacementMap(mapPath));
    writeMap(u8"SOTC_TEXTURE_MAP_V2\n0400123456789abc\tone.png\n");
    assert(!mods::readReplacementMap(mapPath));
    std::error_code linkError;
    mods::fs::create_symlink(mods::fs::absolute(path), mappedFolder / "outside.png", linkError);
    if (!linkError)
        assert(mods::mappedImage(mappedFolder, "outside.png").empty());

    // One synthetic block per BC7 mode, in order. Pillow 13.0.0's DDS
    // decoder produced these RGBA hashes after conversion to PS2 alpha.
    constexpr std::array<std::array<uint8_t, 16>, 8> bc7Blocks{{
        {0x29, 0xb0, 0x79, 0x48, 0x30, 0xda, 0x0f, 0xff, 0x2d, 0xce, 0x05, 0x8a, 0x9c, 0x0d, 0xa5, 0x00},
        {0x5e, 0xd6, 0xb2, 0xc1, 0x28, 0xd5, 0x83, 0x51, 0xf9, 0x71, 0x80, 0x24, 0xc9, 0x22, 0x50, 0x12},
        {0xa4, 0xcf, 0xc5, 0x63, 0x0c, 0x62, 0xb6, 0x3f, 0x60, 0x20, 0x27, 0x3e, 0xa0, 0x19, 0x95, 0x81},
        {0x48, 0x3a, 0x81, 0xce, 0xcf, 0x82, 0xf3, 0x85, 0x08, 0xb1, 0x1f, 0xea, 0xdc, 0xcf, 0x71, 0x78},
        {0x90, 0x6c, 0x28, 0xef, 0x2c, 0xfb, 0x3e, 0xff, 0xe7, 0x58, 0x56, 0x42, 0x64, 0x8b, 0x7e, 0x27},
        {0xe0, 0x5c, 0x77, 0x13, 0xf2, 0x1f, 0x94, 0x41, 0x9e, 0xc7, 0xf7, 0x30, 0x15, 0xa3, 0x93, 0xb5},
        {0x40, 0xb2, 0x8f, 0xd7, 0xda, 0xdf, 0x23, 0x81, 0xe5, 0xeb, 0x73, 0x02, 0x26, 0xa2, 0x70, 0x0d},
        {0x80, 0x37, 0xda, 0x88, 0x01, 0x03, 0xfc, 0x6b, 0x26, 0x7f, 0x08, 0x8c, 0x7c, 0xb5, 0xc5, 0xe7},
    }};
    constexpr std::array<uint32_t, 8> bc7Hashes{
        0xf03db404u, 0x3a9af382u, 0xb70a4d58u, 0x21513491u, 0xdd94a5b4u, 0xb2609fefu, 0xfd763ffdu, 0x591229fcu,
    };
    auto bc7 = ddsHeader(4, 32, "DX10");
    bc7.resize(148);
    put32(bc7, 128, 98); // BC7_UNORM
    put32(bc7, 132, 3);
    put32(bc7, 140, 1);
    put32(bc7, 144, 1);
    for (const auto &block : bc7Blocks)
        append(bc7, block);
    write(ddsOnlyPath, bc7);
    assert(mods::loadDds(ddsOnlyPath, 4, 32, false, texture));
    assert(texture.pixels.size() == 8 * 64);
    for (size_t mode = 0; mode < bc7Hashes.size(); ++mode)
    {
        uint32_t hash = 0x811c9dc5u;
        for (size_t i = 64 * mode; i < 64 * (mode + 1); ++i)
            hash = (hash ^ texture.pixels[i]) * 0x01000193u;
        assert(hash == bc7Hashes[mode]);
    }
    bc7[148] = 0; // BC7's mode field contains no set bit.
    write(ddsOnlyPath, bc7);
    assert(!mods::loadReplacement(folder, ddsOnlyId, 4, 32, false, texture));
    assert(texture.width == 4 && texture.height == 32);
    return 0;
}
