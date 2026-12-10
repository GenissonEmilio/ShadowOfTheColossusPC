#pragma once

#include "sotc_texture_bc7.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <istream>

namespace sotc_texture_mods::dds
{
    enum class Compression { BC1, BC2, BC3, BC7 };

    struct Header
    {
        uint32_t width{}, height{}, levels{};
        Compression compression{};
        bool opaque{};

        unsigned blockBytes() const { return compression == Compression::BC1 ? 8 : 16; }
    };

    inline uint32_t le32(const uint8_t *bytes)
    {
        return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
    }

    inline size_t levelSize(uint32_t width, uint32_t height, const Header &header)
    {
        return size_t((width + 3) / 4) * ((height + 3) / 4) * header.blockBytes();
    }

    inline uint64_t encodedSize(const Header &header)
    {
        uint64_t bytes = 0;
        uint32_t width = header.width, height = header.height;
        for (uint32_t level = 0; level < header.levels; ++level)
        {
            bytes += levelSize(width, height, header);
            width = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
        return bytes;
    }

    inline bool readHeader(std::istream &stream, uintmax_t bytes, uint32_t maxDimension, Header &header)
    {
        uint8_t data[128];
        if (bytes < sizeof(data) || !stream.read(reinterpret_cast<char *>(data), sizeof(data)) ||
            std::memcmp(data, "DDS ", 4) != 0 || le32(data + 4) != 124 || le32(data + 76) != 32 ||
            !(le32(data + 80) & 0x4) || le32(data + 112) != 0 || le32(data + 24) > 1)
            return false;
        header.width = le32(data + 16);
        header.height = le32(data + 12);
        header.levels = std::max(1u, le32(data + 28));
        if (!header.width || !header.height || header.width > maxDimension || header.height > maxDimension ||
            header.levels > uint32_t(std::bit_width(std::max(header.width, header.height))))
            return false;

        bytes -= sizeof(data);
        const auto *fourCC = data + 84;
        if (std::memcmp(fourCC, "DXT1", 4) == 0)
            header.compression = Compression::BC1;
        else if (std::memcmp(fourCC, "DXT3", 4) == 0)
            header.compression = Compression::BC2;
        else if (std::memcmp(fourCC, "DXT5", 4) == 0)
            header.compression = Compression::BC3;
        else if (std::memcmp(fourCC, "DX10", 4) == 0)
        {
            uint8_t dx10[20];
            if (bytes < sizeof(dx10) || !stream.read(reinterpret_cast<char *>(dx10), sizeof(dx10)) ||
                le32(dx10 + 4) != 3 || (le32(dx10 + 8) & 4) || le32(dx10 + 12) != 1)
                return false; // one non-cubemap Texture2D
            bytes -= sizeof(dx10);
            const uint32_t alphaMode = le32(dx10 + 16);
            if (alphaMode != 0 && alphaMode != 1 && alphaMode != 3)
                return false; // unspecified, straight, and opaque alpha
            header.opaque = alphaMode == 3;
            switch (le32(dx10))
            {
            case 71: case 72: header.compression = Compression::BC1; break;
            case 74: case 75: header.compression = Compression::BC2; break;
            case 77: case 78: header.compression = Compression::BC3; break;
            case 98: case 99: header.compression = Compression::BC7; break;
            default: return false;
            }
        }
        else
            return false;
        return bytes >= encodedSize(header);
    }

    using Color = std::array<uint8_t, 4>;

    inline Color expand565(uint16_t packed)
    {
        const unsigned red = packed >> 11, green = (packed >> 5) & 63u, blue = packed & 31u;
        return {uint8_t((red << 3) | (red >> 2)), uint8_t((green << 2) | (green >> 4)),
                uint8_t((blue << 3) | (blue >> 2)), 255};
    }

    inline Color blend(Color first, const Color &second, unsigned firstWeight, unsigned divisor)
    {
        for (unsigned i = 0; i < 3; ++i)
            first[i] = uint8_t((firstWeight * first[i] + second[i]) / divisor);
        return first;
    }

    inline std::array<Color, 16> decodeBlock(const uint8_t *block, const Header &header)
    {
        std::array<Color, 16> pixels;
        if (header.compression == Compression::BC7)
        {
            bc7::decode(block, pixels.data(), 16);
            if (header.opaque)
                for (auto &pixel : pixels) pixel[3] = 255;
            return pixels;
        }
        const bool bc1 = header.compression == Compression::BC1;
        const auto *color = block + (bc1 ? 0 : 8);
        const uint32_t endpoints = le32(color);
        const uint16_t first = uint16_t(endpoints), second = uint16_t(endpoints >> 16);
        const bool fourColors = !bc1 || first > second;
        std::array<Color, 4> palette{expand565(first), expand565(second), {}, {}};
        palette[2] = fourColors ? blend(palette[0], palette[1], 2, 3) : blend(palette[0], palette[1], 1, 2);
        if (fourColors)
            palette[3] = blend(palette[1], palette[0], 2, 3);

        const uint32_t colorIndices = le32(color + 4);
        for (unsigned i = 0; i < pixels.size(); ++i)
            pixels[i] = palette[(colorIndices >> (2 * i)) & 3];
        if (header.opaque)
            for (auto &pixel : pixels) pixel[3] = 255;
        else if (header.compression == Compression::BC2)
            for (unsigned i = 0; i < pixels.size(); ++i)
                pixels[i][3] = uint8_t(17 * ((block[i / 2] >> (4 * (i % 2))) & 15));
        else if (header.compression == Compression::BC3)
        {
            const unsigned firstAlpha = block[0], secondAlpha = block[1];
            std::array<uint8_t, 8> alphas{block[0], block[1], 0, 0, 0, 0, 0, 255};
            const unsigned steps = firstAlpha > secondAlpha ? 7 : 5;
            for (unsigned i = 1; i < steps; ++i)
                alphas[i + 1] = uint8_t(((steps - i) * firstAlpha + i * secondAlpha) / steps);
            const uint64_t indices = uint64_t(le32(block + 2)) | (uint64_t(block[6]) << 32) | (uint64_t(block[7]) << 40);
            for (unsigned i = 0; i < pixels.size(); ++i)
                pixels[i][3] = alphas[(indices >> (3 * i)) & 7];
        }
        return pixels;
    }

    inline bool decodeLevel(const uint8_t *encoded, const Header &header, uint32_t width, uint32_t height, uint8_t *out)
    {
        for (uint32_t y = 0; y < height; y += 4)
            for (uint32_t x = 0; x < width; x += 4)
            {
                if (header.compression == Compression::BC7 && !encoded[0])
                    return false; // The eight unary mode bits are all clear.
                const auto pixels = decodeBlock(encoded, header);
                encoded += header.blockBytes();
                const auto rows = std::min(4u, height - y), columns = std::min(4u, width - x);
                for (uint32_t row = 0; row < rows; ++row)
                    std::memcpy(out + (size_t(y + row) * width + x) * 4, pixels.data() + 4 * row, columns * 4);
            }
        return true;
    }
}
