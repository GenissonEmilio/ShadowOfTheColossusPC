// JPEG for the co-op picture, with private copies of raylib's stb codecs so
// they cannot clash with the ones raylib builds for its own image loading.
#include "coop_jpeg.h"

#include <cstdlib>
#include <cstring>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace coop::jpeg
{
    bool encode(const uint8_t *rgba, int width, int height, int stride, int quality, std::vector<uint8_t> &out)
    {
        out.clear();
        if (!rgba || width <= 0 || height <= 0 || stride < width * 4)
            return false;
        // stb reads tightly packed rows: repack RGB (a quarter less to read).
        static thread_local std::vector<uint8_t> packed;
        packed.resize(static_cast<size_t>(width) * height * 3u);
        for (int y = 0; y < height; ++y)
        {
            const uint8_t *src = rgba + static_cast<size_t>(y) * stride;
            uint8_t *dst = packed.data() + static_cast<size_t>(y) * width * 3u;
            for (int x = 0; x < width; ++x, src += 4, dst += 3)
            {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            }
        }
        const auto write = [](void *context, void *data, int size)
        {
            auto *bytes = static_cast<std::vector<uint8_t> *>(context);
            const auto *p = static_cast<const uint8_t *>(data);
            bytes->insert(bytes->end(), p, p + size);
        };
        return stbi_write_jpg_to_func(write, &out, width, height, 3, packed.data(), quality) != 0 && !out.empty();
    }

    bool decode(const uint8_t *data, size_t size, std::vector<uint8_t> &rgba, int &width, int &height)
    {
        if (!data || size == 0 || size > 0x7FFFFFFFu)
            return false;
        int w = 0, h = 0, channels = 0;
        stbi_uc *pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &channels, 4);
        if (!pixels)
            return false;
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        {
            stbi_image_free(pixels);
            return false;
        }
        rgba.assign(pixels, pixels + static_cast<size_t>(w) * h * 4u);
        stbi_image_free(pixels);
        width = w;
        height = h;
        return true;
    }
}
