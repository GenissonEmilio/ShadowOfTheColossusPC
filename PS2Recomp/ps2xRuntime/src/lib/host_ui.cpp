#include "host_ui.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace ui
{
namespace
{
#include "ui_fonts.inc"

    constexpr short kEnd = -32768;
    struct LineIcon
    {
        float box, stroke;
        const short *lines;
        int count;
        template <int N>
        constexpr LineIcon(float box, float stroke, const short (&lines)[N]) : box(box), stroke(stroke), lines(lines), count(N) {}
    };
#include "host_ui_icons.inc"

    struct FaceData
    {
        const unsigned char *data;
        int bytes;
        float ascent, height, capitals; // in ems; raylib sizes fonts by `height`
    };
    constexpr FaceData kFaces[] = {
        {kRobotoRegular, sizeof(kRobotoRegular), 0.9277f, 1.1719f, 0.711f},
        {kRobotoMedium, sizeof(kRobotoMedium), 0.9277f, 1.1719f, 0.711f},
        {kNotoSerifRegular, sizeof(kNotoSerifRegular), 1.069f, 1.362f, 0.714f},
    };
    const FaceData &dataOf(Face face) { return kFaces[static_cast<int>(face)]; }

    std::vector<int> &codepoints()
    {
        static std::vector<int> list = []
        {
            std::vector<int> all;
            for (int c = 0x20; c <= 0x7E; ++c) all.push_back(c);
            for (int c = 0xA0; c <= 0x17F; ++c) all.push_back(c);
            for (int c : {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2039, 0x203A, 0x2212}) all.push_back(c);
            return all;
        }();
        return list;
    }

    // Index in codepoints(), which every font here is loaded with.
    int glyphIndex(int codepoint)
    {
        const auto &list = codepoints();
        const auto found = std::lower_bound(list.begin(), list.end(), codepoint);
        return found != list.end() && *found == codepoint ? static_cast<int>(found - list.begin()) : '?' - 0x20;
    }

    // Glyph widths in ems. Text is laid out with these, so that measuring
    // needs no texture and small sizes do not add up rounding errors.
    const std::vector<float> &advances(Face face)
    {
        static std::vector<float> widths[3];
        auto &result = widths[static_cast<int>(face)];
        if (result.empty())
        {
            constexpr int kEm = 128;
            const FaceData &font = dataOf(face);
            auto &list = codepoints();
            const int count = static_cast<int>(list.size());
            GlyphInfo *glyphs = LoadFontData(font.data, font.bytes, static_cast<int>(std::lround(kEm * font.height)), list.data(), count, FONT_DEFAULT);
            for (int i = 0; i < count; ++i)
                result.push_back(glyphs ? static_cast<float>(glyphs[i].advanceX) / kEm : 0.5f);
            if (glyphs)
                UnloadFontData(glyphs, count);
        }
        return result;
    }

    const Font &fontAt(Face face, int size)
    {
        static std::map<std::pair<Face, int>, Font> fonts;
        const auto [entry, added] = fonts.try_emplace({face, size});
        if (added)
        {
            // Resizing the window asks for new sizes. Keep the recent ones only.
            if (fonts.size() > 24)
            {
                for (auto it = fonts.begin(); it != fonts.end();)
                {
                    if (it == entry) { ++it; continue; }
                    UnloadFont(it->second);
                    it = fonts.erase(it);
                }
            }
            const FaceData &font = dataOf(face);
            auto &list = codepoints();
            entry->second = LoadFontFromMemory(".ttf", font.data, font.bytes, static_cast<int>(std::lround(size * font.height)),
                                               list.data(), static_cast<int>(list.size()));
        }
        return entry->second;
    }

    // A white texture whose alpha is coverage(x, y) at each pixel's centre.
    template <class Coverage>
    Texture2D maskTexture(int size, Coverage &&coverage)
    {
        Image image = GenImageColor(size, size, Color{255, 255, 255, 0});
        auto *pixels = static_cast<Color *>(image.data);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                pixels[y * size + x].a = static_cast<unsigned char>(std::lround(255.0f * std::clamp(coverage(x + 0.5f, y + 0.5f), 0.0f, 1.0f)));
        Texture2D texture = LoadTextureFromImage(image);
        UnloadImage(image);
        return texture;
    }

    template <class Key, class Make>
    Texture2D cached(std::map<Key, Texture2D> &cache, const Key &key, Make &&make)
    {
        if (const auto found = cache.find(key); found != cache.end())
            return found->second;
        if (cache.size() >= 64)
        {
            for (const auto &old : cache)
                UnloadTexture(old.second);
            cache.clear();
        }
        return cache[key] = make();
    }

    // A disc of the given radius (line = 0) or its outline.
    Texture2D disc(int radius, int line)
    {
        static std::map<std::pair<int, int>, Texture2D> discs;
        return cached(discs, std::pair{radius, line}, [&]
        {
            return maskTexture(radius * 2, [&](float x, float y)
            {
                const float distance = std::hypot(x - radius, y - radius);
                const float outside = std::clamp(radius - distance + 0.5f, 0.0f, 1.0f);
                return line == 0 ? outside : outside - std::clamp(radius - line - distance + 0.5f, 0.0f, 1.0f);
            });
        });
    }

    Color mix(Color a, Color b, float t)
    {
        const auto channel = [t](unsigned char x, unsigned char y) { return static_cast<unsigned char>(std::lround(x + (y - x) * t)); };
        return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b), channel(a.a, b.a)};
    }
}

int measure(Face face, const char *text, int size)
{
    const auto &widths = advances(face);
    float width = 0.0f;
    for (int bytes = 0; *text; text += bytes)
        width += widths[glyphIndex(GetCodepointNext(text, &bytes))];
    return static_cast<int>(std::ceil(width * size));
}

void text(Face face, const char *text, int x, int y, int size, Color color)
{
    const Font &font = fontAt(face, size);
    if (!font.glyphs)
        return;
    const FaceData &data = dataOf(face);
    const auto &widths = advances(face);
    const int top = static_cast<int>(std::lround(y + size * (0.5f + data.capitals * 0.5f))) - static_cast<int>(size * data.ascent);
    float pen = static_cast<float>(x);
    for (int bytes = 0; *text; text += bytes)
    {
        const int i = std::min(glyphIndex(GetCodepointNext(text, &bytes)), font.glyphCount - 1);
        const Rectangle source = font.recs[i];
        // Whole pixels: the glyphs are made at the size they are shown.
        DrawTextureRec(font.texture, source, {std::round(pen) + font.glyphs[i].offsetX, static_cast<float>(top + font.glyphs[i].offsetY)}, color);
        pen += widths[i] * size;
    }
}

void icon(Icon icon, float x, float y, float size, Color color)
{
    static std::map<std::pair<Icon, int>, Texture2D> icons;
    const int pixels = std::max(4, static_cast<int>(std::lround(size)));
    const Texture2D texture = cached(icons, std::pair{icon, pixels}, [&]
    {
        const LineIcon &shape = kIcons[static_cast<int>(icon)];
        const float scale = pixels / shape.box;
        const float half = std::max(0.5f, shape.stroke * scale * 0.5f);
        return maskTexture(pixels, [&](float px, float py)
        {
            float nearest = 1e9f;
            for (int i = 0; i + 3 < shape.count; i += 2)
            {
                if (shape.lines[i] == kEnd) { --i; continue; }
                if (shape.lines[i + 2] == kEnd) continue;
                const float ax = shape.lines[i] * scale / 100, ay = shape.lines[i + 1] * scale / 100;
                const float dx = shape.lines[i + 2] * scale / 100 - ax, dy = shape.lines[i + 3] * scale / 100 - ay;
                const float length = dx * dx + dy * dy;
                const float along = length > 0 ? std::clamp(((px - ax) * dx + (py - ay) * dy) / length, 0.0f, 1.0f) : 0.0f;
                nearest = std::min(nearest, std::hypot(px - ax - dx * along, py - ay - dy * along));
            }
            return half - nearest + 0.5f;
        });
    });
    DrawTexture(texture, static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)), color);
}

void surface(Rectangle area, float radius, Color top, Color bottom, Color border, float line)
{
    const float x = std::round(area.x), y = std::round(area.y), w = std::round(area.width), h = std::round(area.height);
    const int r = std::clamp(static_cast<int>(std::lround(radius)), 1, std::max(1, static_cast<int>(std::min(w, h) / 2)));
    if (w < 2 || h < 2)
        return;
    const auto shade = [&](float row) { return mix(top, bottom, std::clamp(row / h, 0.0f, 1.0f)); };
    const Texture2D fill = disc(r, 0);
    for (int row = 0; row < r; ++row)
        for (const bool lower : {false, true})
        {
            const float target = lower ? h - 1 - row : row, source = lower ? 2 * r - 1 - row : row;
            const Color color = shade(target);
            DrawTexturePro(fill, {0, source, float(r), 1}, {x, y + target, float(r), 1}, {0, 0}, 0, color);
            DrawTexturePro(fill, {float(r), source, float(r), 1}, {x + w - r, y + target, float(r), 1}, {0, 0}, 0, color);
            // The middle of a row is as covered as the disc's own middle.
            DrawTexturePro(fill, {float(r), source, 0, 1}, {x + r, y + target, w - 2 * r, 1}, {0, 0}, 0, color);
        }
    DrawRectangleGradientV(static_cast<int>(x), static_cast<int>(y + r), static_cast<int>(w), static_cast<int>(h - 2 * r),
                           shade(float(r)), shade(h - r));
    if (border.a == 0 || line <= 0)
        return;
    const int thick = std::clamp(static_cast<int>(std::lround(line)), 1, r);
    const Texture2D outline = disc(r, thick);
    DrawTextureRec(outline, {0, 0, float(r), float(r)}, {x, y}, border);
    DrawTextureRec(outline, {float(r), 0, float(r), float(r)}, {x + w - r, y}, border);
    DrawTextureRec(outline, {0, float(r), float(r), float(r)}, {x, y + h - r}, border);
    DrawTextureRec(outline, {float(r), float(r), float(r), float(r)}, {x + w - r, y + h - r}, border);
    const int left = static_cast<int>(x), upper = static_cast<int>(y), across = static_cast<int>(w) - 2 * r, down = static_cast<int>(h) - 2 * r;
    DrawRectangle(left + r, upper, across, thick, border);
    DrawRectangle(left + r, upper + static_cast<int>(h) - thick, across, thick, border);
    DrawRectangle(left, upper + r, thick, down, border);
    DrawRectangle(left + static_cast<int>(w) - thick, upper + r, thick, down, border);
}
}
