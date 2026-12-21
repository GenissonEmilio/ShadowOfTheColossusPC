#pragma once
// Lettering for the title menu's Multiplayer pages, made from the game's own
// font textures while the game runs. Only recipes live here: which letter
// sits where in which texture, never a pixel of the game.
//
// The title menu's items ("New Game", "Load Game", "Options") are prerendered
// in load_title_font2_us with a dark halo. Other words in the same font and
// size are spread over the memory card phrases of that texture and the
// Options screen's option_font2_e; the digits come from number_set_10x14,
// scaled to the letters' height.
//
// The Brazilian Portuguese disc the launcher can make keeps those textures'
// names but lays their phrases out anew, in Portuguese: its letters have
// their own recipes (kRecipesPt), with save_font2_us as one more donor. Which
// set applies is told by the atlas itself (fingerprint below); an atlas that
// matches neither gets no lettering at all rather than wrong letters. A label is built letter by letter on the
// items' baseline, gets the same halo, and is written back into rows of
// load_title_font2_us that the game leaves empty, in its own 16 colours.
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace sotc_title_lettering
{
    enum Donor : uint8_t
    {
        LoadTitle,   // load_title_font2_us: the items, "(Hard Mode)" and the memory card phrases
        OptionFont,  // option_font2_e: the Options screen
        NumberSet,   // number_set_10x14: digits, larger than the letters
        SaveFont,    // save_font2_us: the memory card screens (Portuguese only)
        DonorCount
    };
    inline constexpr std::array<std::string_view, DonorCount> kDonorNames{
        "load_title_font2_us", "option_font2_e", "number_set_10x14", "save_font2_us"};

    // x0..x1 (exclusive) and y0..y1 (exclusive) in texels; base is the row
    // the letters without descenders end on (the baseline).
    struct Recipe
    {
        char32_t c;
        uint8_t donor, x0, x1, y0, y1, base;
    };
    // Found by splitting the phrases of each texture at their known text
    // (column profile, widths by letter), first from the items' own row,
    // then the Options screen, then the memory card phrases.
    inline constexpr Recipe kRecipes[] = {
        {'!', 0, 160, 164, 60, 72, 70},
        {'\'', 0, 236, 238, 30, 44, 40},
        {'(', 0, 6, 10, 129, 149, 143},
        {')', 0, 78, 83, 129, 149, 143},
        {',', 0, 39, 43, 45, 58, 55},
        {'-', 2, 41, 49, 15, 28, 27},
        {'.', 0, 105, 109, 75, 89, 85},
        {'/', 0, 173, 178, 45, 58, 55},
        {'0', 2, 0, 10, 1, 14, 13},
        {'1', 2, 11, 17, 1, 14, 13},
        {'2', 2, 20, 30, 1, 14, 13},
        {'3', 2, 30, 40, 1, 14, 13},
        {'4', 2, 40, 50, 1, 14, 13},
        {'5', 2, 50, 60, 1, 14, 13},
        {'6', 2, 0, 10, 15, 28, 27},
        {'7', 2, 11, 19, 15, 28, 27},
        {'8', 2, 20, 30, 15, 28, 27},
        {'9', 2, 30, 39, 15, 28, 27},
        {':', 2, 51, 55, 15, 28, 27},
        {'?', 0, 191, 199, 15, 29, 26},
        {'A', 1, 196, 205, 0, 14, 10},
        {'B', 1, 50, 59, 0, 14, 10},
        {'C', 1, 201, 210, 30, 41, 40},
        {'D', 1, 105, 115, 120, 133, 130},
        {'E', 0, 12, 21, 0, 12, 10},
        {'F', 1, 184, 192, 105, 119, 115},
        {'G', 0, 38, 47, 106, 127, 120},
        {'H', 0, 10, 19, 129, 149, 143},
        {'I', 1, 106, 108, 30, 41, 40},
        {'J', 1, 142, 149, 75, 89, 85},
        {'K', 0, 81, 90, 183, 197, 194},
        {'L', 0, 87, 94, 106, 127, 120},
        {'M', 0, 45, 55, 129, 149, 143},
        {'N', 0, 7, 15, 106, 127, 120},
        {'O', 0, 170, 180, 106, 127, 120},
        {'P', 1, 123, 132, 0, 14, 10},
        {'R', 1, 1, 9, 15, 29, 25},
        {'S', 1, 0, 8, 0, 14, 10},
        {'T', 0, 196, 206, 168, 181, 179},
        {'U', 1, 194, 204, 135, 149, 145},
        {'V', 1, 41, 50, 30, 41, 40},
        {'W', 0, 1, 14, 15, 29, 26},
        {'Y', 0, 55, 65, 0, 12, 10},
        {'a', 0, 47, 54, 106, 127, 120},
        {'b', 1, 53, 62, 30, 41, 40},
        {'c', 1, 8, 16, 0, 14, 10},
        {'d', 0, 109, 117, 106, 127, 120},
        {'e', 0, 15, 22, 106, 127, 120},
        {'f', 1, 122, 127, 120, 133, 130},
        {'g', 1, 62, 69, 15, 29, 25},
        {'h', 1, 71, 80, 105, 119, 115},
        {'i', 0, 193, 196, 106, 127, 120},
        {'k', 1, 131, 139, 90, 103, 100},
        {'l', 1, 132, 136, 0, 14, 10},
        {'m', 0, 54, 66, 106, 127, 120},
        {'n', 0, 204, 212, 106, 127, 120},
        {'o', 0, 94, 102, 106, 127, 120},
        {'p', 0, 180, 188, 106, 127, 120},
        {'r', 0, 27, 32, 129, 149, 143},
        {'s', 0, 212, 219, 106, 127, 120},
        {'t', 0, 188, 193, 106, 127, 120},
        {'u', 1, 164, 172, 15, 29, 25},
        {'v', 1, 100, 107, 15, 29, 25},
        {'w', 0, 22, 34, 106, 127, 120},
        {'y', 0, 57, 66, 75, 89, 85},
        {'z', 1, 191, 197, 45, 58, 55},
    };

    // The Portuguese disc's textures: the items' row ("Novo Jogo Carregar
    // Opções", "(Modo Difícil)"), the Options screen and the memory card
    // phrases, split the same way; the digits are number_set_10x14's, as above.
    inline constexpr Recipe kRecipesPt[] = {
        {U'!', 3, 178, 183, 233, 250, 245},
        {U'(', 3, 1, 5, 45, 60, 55},
        {U')', 0, 86, 90, 129, 151, 143},
        {U'-', 3, 206, 211, 135, 150, 146},
        {U'.', 3, 135, 139, 45, 60, 55},
        {U'0', 2, 0, 10, 1, 14, 13},
        {U'1', 2, 11, 17, 1, 14, 13},
        {U'2', 2, 20, 30, 1, 14, 13},
        {U'3', 2, 30, 40, 1, 14, 13},
        {U'4', 2, 40, 50, 1, 14, 13},
        {U'5', 2, 50, 60, 1, 14, 13},
        {U'6', 2, 0, 10, 15, 28, 27},
        {U'7', 2, 11, 19, 15, 28, 27},
        {U'8', 2, 20, 30, 15, 28, 27},
        {U'9', 2, 30, 39, 15, 28, 27},
        {U':', 2, 51, 55, 15, 28, 27},
        {U'?', 3, 145, 153, 60, 75, 70},
        {U'A', 1, 126, 136, 105, 120, 115},
        {U'B', 3, 246, 254, 233, 250, 245},
        {U'C', 1, 78, 87, 90, 105, 100},
        {U'D', 3, 93, 103, 0, 15, 10},
        {U'E', 3, 13, 22, 0, 15, 10},
        {U'F', 3, 119, 126, 233, 250, 245},
        {U'H', 1, 187, 196, 45, 60, 55},
        {U'I', 1, 91, 94, 30, 45, 40},
        {U'J', 0, 41, 49, 106, 128, 120},
        {U'K', 3, 238, 246, 233, 250, 245},
        {U'L', 3, 167, 173, 168, 185, 180},
        {U'M', 1, 59, 72, 105, 120, 115},
        {U'N', 3, 1, 11, 152, 168, 164},
        {U'O', 0, 170, 180, 106, 128, 120},
        {U'P', 3, 5, 13, 45, 60, 55},
        {U'R', 3, 85, 93, 0, 15, 10},
        {U'S', 3, 228, 236, 15, 30, 25},
        {U'T', 1, 61, 69, 0, 15, 10},
        {U'V', 1, 0, 10, 45, 60, 55},
        {U'Z', 1, 197, 205, 120, 135, 130},
        {U'a', 1, 177, 185, 180, 195, 190},
        {U'b', 1, 13, 22, 45, 60, 55},
        {U'c', 3, 100, 108, 60, 75, 70},
        {U'd', 3, 188, 197, 0, 15, 10},
        {U'e', 0, 114, 122, 106, 128, 120},
        {U'f', 0, 63, 68, 129, 151, 143},
        {U'g', 3, 206, 214, 45, 60, 55},
        {U'h', 1, 21, 30, 0, 15, 10},
        {U'i', 1, 214, 218, 135, 150, 145},
        {U'j', 3, 139, 143, 135, 150, 146},
        {U'l', 1, 17, 21, 15, 30, 25},
        {U'm', 1, 112, 125, 60, 75, 70},
        {U'n', 1, 178, 187, 135, 150, 145},
        {U'o', 1, 105, 114, 75, 90, 85},
        {U'p', 3, 140, 148, 185, 201, 197},
        {U'q', 3, 223, 232, 168, 185, 180},
        {U'r', 3, 33, 39, 201, 217, 213},
        {U's', 3, 205, 212, 0, 15, 10},
        {U't', 3, 101, 107, 90, 105, 100},
        {U'u', 1, 72, 81, 105, 120, 115},
        {U'v', 0, 23, 30, 106, 128, 120},
        {U'w', 3, 41, 52, 168, 185, 180},
        {U'x', 1, 196, 203, 90, 105, 100},
        {U'y', 3, 184, 193, 30, 45, 40},
        {U'z', 1, 171, 177, 180, 195, 190},
        {U'Á', 1, 204, 214, 195, 210, 205},
        {U'á', 3, 198, 206, 135, 150, 146},
        {U'â', 1, 210, 218, 30, 45, 40},
        {U'ã', 1, 172, 180, 120, 135, 130},
        {U'ç', 1, 34, 42, 45, 60, 55},
        {U'é', 1, 217, 225, 15, 30, 25},
        {U'ê', 3, 24, 32, 15, 30, 25},
        {U'í', 0, 68, 71, 129, 151, 143},
        {U'ó', 3, 164, 172, 90, 105, 100},
        {U'õ', 1, 146, 155, 75, 90, 85},
    };

    enum class Language
    {
        English,
        Portuguese
    };
    struct Font
    {
        Language language;
        const Recipe *recipes;
        size_t count;
        uint32_t fingerprint; // of load_title_font2_us's items' row (see fingerprint())
    };
    inline constexpr Font kFonts[] = {
        {Language::English, kRecipes, std::size(kRecipes), 0x0AD01023u},
        {Language::Portuguese, kRecipesPt, std::size(kRecipesPt), 0xE546487Bu},
    };
    inline constexpr const Font &kEnglish = kFonts[0];

    inline const Recipe *recipe(const Font &font, char32_t c)
    {
        for (size_t i = 0; i < font.count; ++i)
            if (font.recipes[i].c == c)
                return &font.recipes[i];
        return nullptr;
    }
    inline const Recipe *recipe(char c) { return recipe(kEnglish, static_cast<unsigned char>(c)); }
    // The donors a font takes letters from.
    inline bool uses(const Font &font, Donor d)
    {
        for (size_t i = 0; i < font.count; ++i)
            if (font.recipes[i].donor == d)
                return true;
        return false;
    }
    // An accented letter as its plain one.
    inline char32_t unaccented(char32_t c)
    {
        static constexpr std::u32string_view from = U"ÁÀÂÃÄáàâãäÉÈÊËéèêëÍÌÎÏíìîïÓÒÔÕÖóòôõöÚÙÛÜúùûüÇçÑñ";
        static constexpr std::u32string_view to   = U"AAAAAaaaaaEEEEeeeeIIIIiiiiOOOOOoooooUUUUuuuuCcNn";
        const size_t i = from.find(c);
        return i == std::u32string_view::npos ? c : to[i];
    }
    // UTF-8 to code points (a stray byte stands for itself).
    inline std::u32string decode(std::string_view text)
    {
        std::u32string out;
        for (size_t i = 0; i < text.size();)
        {
            const auto b = static_cast<unsigned char>(text[i]);
            const int n = b >= 0xF0u ? 3 : b >= 0xE0u ? 2 : b >= 0xC0u ? 1 : 0;
            char32_t c = n ? b & (0x3Fu >> n) : b;
            bool ok = i + static_cast<size_t>(n) < text.size() + (n ? 0 : 1);
            for (int k = 1; ok && k <= n; ++k)
            {
                const auto t = static_cast<unsigned char>(text[i + static_cast<size_t>(k)]);
                ok = (t & 0xC0u) == 0x80u;
                c = (c << 6) | (t & 0x3Fu);
            }
            out.push_back(ok ? c : b);
            i += ok ? static_cast<size_t>(n) + 1 : 1;
        }
        return out;
    }
    // Letters the game's small font does not have, as the nearest one it has.
    inline char substitute(char c)
    {
        switch (c)
        {
        case 'Q': return 'O';
        case 'Z': return 'z';
        case 'X': return 'K';
        case 'j': return 'i';
        case 'q': return 'g';
        case 'x': return 'k';
        case '_': return '-';
        default: return c;
        }
    }

    // A donor texel's ink: alpha (0x80 = opaque) times brightness, 0..1.
    using Sampler = std::function<float(Donor, int x, int y)>;

    constexpr int kHeight = 23;      // an item's sprite height
    constexpr int kBaseline = 15;    // the items' baseline within it
    constexpr int kInkStart = 7;     // the items' first letter starts 7 texels in
    constexpr int kWordSpace = 4;
    constexpr float kDigitScale = 0.8f; // number_set digits to the letters' height

    struct Mask
    {
        int width = 0;
        std::vector<float> ink; // kHeight rows of width
        float at(int x, int y) const { return x < 0 || y < 0 || x >= width || y >= kHeight ? 0.0f : ink[static_cast<size_t>(y * width + x)]; }
    };

    // The ink of a line of text, kInkStart texels of margin on the left and 3
    // on the right (the halo's room).
    inline Mask compose(std::string_view text, const Sampler &sample, const Font &font = kEnglish)
    {
        struct Placed
        {
            const Recipe *r;
            int x;
        };
        std::vector<Placed> placed;
        int x = kInkStart;
        for (char32_t c : decode(text))
        {
            const Recipe *r = recipe(font, c);
            if (!r)
                r = recipe(font, c = unaccented(c));
            if (!r && c < 0x80u)
                r = recipe(font, static_cast<unsigned char>(substitute(static_cast<char>(c))));
            if (!r && c < 0x80u && std::isalpha(static_cast<int>(c)))
                r = recipe(font, static_cast<char32_t>(std::isupper(static_cast<int>(c)) ? std::tolower(static_cast<int>(c)) : std::toupper(static_cast<int>(c))));
            if (!r)
            {
                x += kWordSpace;
                continue;
            }
            placed.push_back({r, x});
            const int w = r->x1 - r->x0;
            x += r->donor == NumberSet ? static_cast<int>(std::lround(w * kDigitScale)) + 1 : w;
        }
        Mask m;
        m.width = x + 3;
        m.ink.assign(static_cast<size_t>(m.width * kHeight), 0.0f);
        for (const Placed &p : placed)
        {
            const Recipe &r = *p.r;
            const auto donor = static_cast<Donor>(r.donor);
            if (donor == NumberSet)
            {
                // Bilinear, from the digit's cell to kDigitScale of its size.
                const int w = static_cast<int>(std::lround((r.x1 - r.x0) * kDigitScale));
                const int h = static_cast<int>(std::lround((r.y1 - r.y0) * kDigitScale));
                const int bottom = static_cast<int>(std::lround((r.base + 1 - r.y0) * kDigitScale)) - 1; // the last row of ink
                for (int y = 0; y < h; ++y)
                    for (int i = 0; i < w; ++i)
                    {
                        const float sx = (i + 0.5f) / kDigitScale - 0.5f, sy = (y + 0.5f) / kDigitScale - 0.5f;
                        const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
                        const float fx = sx - ix, fy = sy - iy;
                        const auto texel = [&](int tx, int ty)
                        {
                            return tx < 0 || ty < 0 || tx >= r.x1 - r.x0 || ty >= r.y1 - r.y0 ? 0.0f : sample(donor, r.x0 + tx, r.y0 + ty);
                        };
                        const float v = (texel(ix, iy) * (1 - fx) + texel(ix + 1, iy) * fx) * (1 - fy) +
                                        (texel(ix, iy + 1) * (1 - fx) + texel(ix + 1, iy + 1) * fx) * fy;
                        const int ty = kBaseline - bottom + y;
                        if (ty >= 0 && ty < kHeight)
                        {
                            float &out = m.ink[static_cast<size_t>(ty * m.width + p.x + i)];
                            out = std::max(out, v);
                        }
                    }
                continue;
            }
            for (int y = r.y0; y < r.y1; ++y)
            {
                const int ty = kBaseline - (r.base - y);
                if (ty < 0 || ty >= kHeight)
                    continue;
                for (int i = 0; i < r.x1 - r.x0; ++i)
                {
                    float &out = m.ink[static_cast<size_t>(ty * m.width + p.x + i)];
                    out = std::max(out, sample(donor, r.x0 + i, y));
                }
            }
        }
        return m;
    }

    // The items' halo: the ink grown by a texel, blurred (sigma 2.5), at most
    // 0.56 opaque, black. Returns brightness and coverage per texel.
    struct Label
    {
        int width = 0;
        std::vector<float> value, alpha; // kHeight rows of width
    };
    inline Label halo(const Mask &m)
    {
        const int w = m.width, h = kHeight;
        std::vector<float> grown(static_cast<size_t>(w * h)), tmp(static_cast<size_t>(w * h)), blur(static_cast<size_t>(w * h));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                float v = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        v = std::max(v, m.at(x + dx, y + dy));
                grown[static_cast<size_t>(y * w + x)] = v;
            }
        constexpr int R = 8;
        std::array<float, 2 * R + 1> k{};
        for (int i = -R; i <= R; ++i)
            k[static_cast<size_t>(i + R)] = std::exp(-(i * i) / (2.0f * 2.5f * 2.5f));
        float sum = 0;
        for (float v : k)
            sum += v;
        for (float &v : k)
            v /= sum;
        // Reflecting edges, like the blur the recipe was measured with.
        const auto reflect = [](int i, int n) { while (i < 0 || i >= n) i = i < 0 ? -i - 1 : 2 * n - i - 1; return i; };
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                float v = 0;
                for (int i = -R; i <= R; ++i)
                    v += k[static_cast<size_t>(i + R)] * grown[static_cast<size_t>(y * w + reflect(x + i, w))];
                tmp[static_cast<size_t>(y * w + x)] = v;
            }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                float v = 0;
                for (int i = -R; i <= R; ++i)
                    v += k[static_cast<size_t>(i + R)] * tmp[static_cast<size_t>(reflect(y + i, h) * w + x)];
                blur[static_cast<size_t>(y * w + x)] = v;
            }
        Label l;
        l.width = w;
        l.value.resize(static_cast<size_t>(w * h));
        l.alpha.resize(static_cast<size_t>(w * h));
        for (size_t i = 0; i < l.value.size(); ++i)
        {
            const float g = m.ink[i];
            const float shade = std::clamp(0.6f * blur[i], 0.0f, 0.56f) * (1 - g);
            const float a = g + shade * (1 - g);
            l.alpha[i] = a;
            l.value[i] = a > 0 ? g / a : 0.0f;
        }
        return l;
    }

    // The nearest of the atlas's 16 colours (RGBA, alpha 0x80 = opaque).
    inline uint8_t nearest(const std::array<std::array<uint8_t, 4>, 16> &palette, float value, float alpha)
    {
        uint8_t best = 0;
        float bestError = 1e9f;
        for (size_t i = 0; i < palette.size(); ++i)
        {
            const auto &p = palette[i];
            const float a = std::min(2.0f * p[3], 255.0f) / 255.0f;
            const float v = (p[0] + p[1] + p[2]) / (3.0f * 255.0f);
            const float e = (v * a - value * alpha) * (v * a - value * alpha) + (a - alpha) * (a - alpha);
            if (e < bestError)
            {
                bestError = e;
                best = static_cast<uint8_t>(i);
            }
        }
        return best;
    }

    // A label's place in the atlas: the rows the game leaves empty.
    struct Rect
    {
        int u = 0, v = 0, w = 0, h = kHeight;
    };
    struct Shelf
    {
        int u, v, w;
    };
    // load_title_font2_us: right of "(Hard Mode)", and two rows under the phrases.
    inline constexpr std::array<Shelf, 3> kShelves{{{90, 129, 166}, {0, 198, 256}, {0, 221, 256}}};

    // Places labels of these widths on the shelves, the labels marked first
    // before the others, each group widest first. A label that does not fit
    // gets w = 0.
    inline std::vector<Rect> pack(const std::vector<int> &widths, const std::vector<bool> &first = {})
    {
        std::vector<Rect> out(widths.size());
        std::vector<size_t> order(widths.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        const auto marked = [&](size_t i) { return i < first.size() && first[i]; };
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return marked(a) != marked(b) ? marked(a) : widths[a] > widths[b];
        });
        std::array<int, kShelves.size()> used{};
        for (size_t i : order)
            for (size_t s = 0; s < kShelves.size(); ++s)
                if (used[s] + widths[i] <= kShelves[s].w)
                {
                    out[i] = {kShelves[s].u + used[s], kShelves[s].v, widths[i], kHeight};
                    used[s] += widths[i];
                    break;
                }
        return out;
    }

    // A 4-bit NTO2 texture in guest memory, read and written texel by texel,
    // swizzled or not (a swizzled one is uploaded as 32-bit and read back as
    // 4-bit: see the native renderer's decoder).
    class Texture4
    {
    public:
        // wordOf: PSMCT32 word address -> index of the guest word (swizzled only).
        bool open(uint8_t *ram, uint32_t header, const std::function<uint32_t(uint32_t, uint32_t, uint32_t)> &addr32 = {},
                  const std::function<uint32_t(uint32_t, uint32_t, uint32_t)> &addr4 = {})
        {
            ram_ = ram;
            header_ = header;
            if (std::memcmp(ram + header, "NTO2", 4) != 0)
                return false;
            const uint32_t format = word(header + 0x1Cu);
            if ((format & 0x3Fu) != 0x14u)
                return false;
            width_ = 1u << ((format >> 16) & 0xFu);
            height_ = 1u << ((format >> 20) & 0xFu);
            pixels_ = header + word(header + 0x14u);
            clut_ = header + word(header + 0x18u);
            swizzled_ = (ram[header + 0x1Fu] & 1u) != 0u;
            if (swizzled_)
            {
                if (!addr32 || !addr4)
                    return false;
                const uint32_t cw = std::max(width_ / 2u, 1u), ch = std::max(height_ / 4u, 1u);
                const uint32_t bw32 = std::max(cw / 64u, 1u);
                wordOf_.assign(static_cast<size_t>(cw) * ch * 2u + 0x1000u, ~0u);
                for (uint32_t i = 0; i < cw * ch; ++i)
                {
                    const uint32_t a = addr32(bw32, i % cw, i / cw) / 4u;
                    if (a < wordOf_.size())
                        wordOf_[a] = i;
                }
                tbw_ = std::max(width_ / 64u, 2u);
                addr4_ = addr4;
            }
            for (size_t i = 0; i < palette_.size(); ++i)
                std::memcpy(palette_[i].data(), ram + clut_ + i * 4u, 4);
            return true;
        }
        uint32_t width() const { return width_; }
        uint32_t height() const { return height_; }
        const std::array<std::array<uint8_t, 4>, 16> &palette() const { return palette_; }

        uint8_t get(uint32_t x, uint32_t y) const
        {
            uint32_t byte;
            bool high;
            if (!locate(x, y, byte, high))
                return 0;
            return high ? ram_[byte] >> 4 : ram_[byte] & 15u;
        }
        void set(uint32_t x, uint32_t y, uint8_t index)
        {
            uint32_t byte;
            bool high;
            if (!locate(x, y, byte, high))
                return;
            ram_[byte] = high ? static_cast<uint8_t>((ram_[byte] & 0x0Fu) | (index << 4)) : static_cast<uint8_t>((ram_[byte] & 0xF0u) | (index & 15u));
        }
        float ink(uint32_t x, uint32_t y) const
        {
            const auto &p = palette_[get(x, y)];
            return std::min(2.0f * p[3], 255.0f) / 255.0f * (p[0] + p[1] + p[2]) / (3.0f * 255.0f);
        }

    private:
        uint32_t word(uint32_t a) const
        {
            uint32_t v;
            std::memcpy(&v, ram_ + a, 4);
            return v;
        }
        bool locate(uint32_t x, uint32_t y, uint32_t &byte, bool &high) const
        {
            if (x >= width_ || y >= height_)
                return false;
            if (!swizzled_)
            {
                byte = pixels_ + (y * width_ + x) / 2u;
                high = (x & 1u) != 0u;
                return true;
            }
            const uint32_t n = addr4_(tbw_, x, y), b = n >> 1;
            const uint32_t w = b / 4u;
            if (w >= wordOf_.size() || wordOf_[w] == ~0u)
                return false;
            byte = pixels_ + wordOf_[w] * 4u + (b & 3u);
            high = (n & 1u) != 0u;
            return true;
        }
        uint8_t *ram_ = nullptr;
        uint32_t header_ = 0, pixels_ = 0, clut_ = 0, width_ = 0, height_ = 0, tbw_ = 2;
        bool swizzled_ = false;
        std::vector<uint32_t> wordOf_;
        std::function<uint32_t(uint32_t, uint32_t, uint32_t)> addr4_;
        std::array<std::array<uint8_t, 4>, 16> palette_{};
    };

    // Which recipes fit this load_title_font2_us: a hash (FNV-1a) of the
    // colours of its items' row, which no lettering is written over. nullptr
    // when it is neither the US nor the Portuguese disc's.
    inline uint32_t fingerprint(const Texture4 &atlas)
    {
        uint32_t hash = 0x811C9DC5u;
        for (uint32_t y = 106; y < 128; ++y)
            for (uint32_t x = 0; x < 256; ++x)
                for (uint8_t byte : atlas.palette()[atlas.get(x, y)])
                    hash = (hash ^ byte) * 0x01000193u;
        return hash;
    }
    inline const Font *fontFor(const Texture4 &atlas)
    {
        const uint32_t hash = fingerprint(atlas);
        for (const Font &f : kFonts)
            if (f.fingerprint == hash)
                return &f;
        return nullptr;
    }

    // Writes a label into the atlas at r (cleared to the transparent colour first).
    inline void write(Texture4 &atlas, const Label &l, const Rect &r)
    {
        uint8_t clear = 0;
        for (size_t i = 0; i < atlas.palette().size(); ++i)
            if (atlas.palette()[i][3] < atlas.palette()[clear][3])
                clear = static_cast<uint8_t>(i);
        for (int y = 0; y < r.h; ++y)
            for (int x = 0; x < r.w; ++x)
            {
                const size_t i = static_cast<size_t>(y * l.width + x);
                const bool inside = x < l.width && y < kHeight;
                atlas.set(static_cast<uint32_t>(r.u + x), static_cast<uint32_t>(r.v + y),
                          inside && l.alpha[i] > 0.02f ? nearest(atlas.palette(), l.value[i], l.alpha[i]) : clear);
            }
    }
    inline void clear(Texture4 &atlas, const Shelf &s)
    {
        Label empty;
        write(atlas, empty, {s.u, s.v, s.w, kHeight});
    }
}
