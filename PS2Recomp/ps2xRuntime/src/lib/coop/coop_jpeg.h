#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::jpeg
{
    // RGBA rows `stride` bytes apart, top row first. Alpha is dropped.
    bool encode(const uint8_t *rgba, int width, int height, int stride, int quality, std::vector<uint8_t> &out);
    // Fills width * height * 4 RGBA bytes.
    bool decode(const uint8_t *data, size_t size, std::vector<uint8_t> &rgba, int &width, int &height);
}
