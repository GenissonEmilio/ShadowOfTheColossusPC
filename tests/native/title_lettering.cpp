// The title menu's lettering without the game: recipes, composition on the
// items' baseline, the halo, the 16-colour palette, the atlas's free rows and
// 4-bit textures read and written swizzled or not. A synthetic font stands in
// for the game's textures.
#include "../../game/overrides/sotc_title_lettering.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace L = sotc_title_lettering;

namespace
{
    int failures = 0;
    void check(bool ok, const char *what)
    {
        if (!ok)
        {
            ++failures;
            std::fprintf(stderr, "FAIL: %s\n", what);
        }
    }
    // Each recipe's box is solid ink from 9 rows above its baseline down to
    // it: the composed mask shows where each letter went.
    float solid(L::Donor d, int x, int y)
    {
        for (const L::Recipe &r : L::kRecipes)
            if (r.donor == d && x >= r.x0 && x < r.x1 && y >= std::max<int>(r.y0, r.base - 9) && y <= r.base)
                return 1.0f;
        return 0.0f;
    }

    std::vector<uint8_t> texture(bool swizzled)
    {
        // A 256 x 256 4-bit NTO2 at 0x100: header, pixels at +0xB0, palette after.
        std::vector<uint8_t> ram(0x100 + 0xB0 + 0x8000 + 0x40, 0);
        uint8_t *h = ram.data() + 0x100;
        std::memcpy(h, "NTO2", 4);
        const uint32_t pixels = 0xB0, clut = 0xB0 + 0x8000, format = 0x01881014u;
        std::memcpy(h + 0x14, &pixels, 4);
        std::memcpy(h + 0x18, &clut, 4);
        std::memcpy(h + 0x1C, &format, 4);
        h[0x1F] = static_cast<uint8_t>(format >> 24) | (swizzled ? 1u : 0u);
        for (int i = 0; i < 16; ++i)
        {
            // grey ramp with rising alpha; entry 0 transparent
            h[clut + i * 4 + 0] = h[clut + i * 4 + 1] = h[clut + i * 4 + 2] = static_cast<uint8_t>(i * 17);
            h[clut + i * 4 + 3] = static_cast<uint8_t>(i * 128 / 15);
        }
        return ram;
    }
    bool open(L::Texture4 &t, std::vector<uint8_t> &ram)
    {
        return t.open(ram.data(), 0x100, [](uint32_t bw, uint32_t x, uint32_t y) { return GSPSMCT32::addrPSMCT32(0, bw, x, y); },
                      [](uint32_t bw, uint32_t x, uint32_t y) { return GSPSMT4::addrPSMT4(0, bw, x, y); });
    }
}

int main()
{
    // Recipes: one per character, inside their texture, baseline in the box.
    std::set<char32_t> seen;
    for (const L::Recipe &r : L::kRecipes)
    {
        check(seen.insert(r.c).second, "one recipe per character");
        check(r.x0 < r.x1 && r.y0 < r.y1 && r.base >= r.y0 && r.base < r.y1, "recipe box and baseline");
        check(r.donor != L::NumberSet || (r.x1 <= 64 && r.y1 <= 64), "digits inside number_set_10x14");
    }
    for (char c : std::string("0123456789.()-:"))
        check(L::recipe(c) != nullptr, "digits and address punctuation");
    for (char c = 'a'; c <= 'z'; ++c)
        check(L::recipe(c) || L::recipe(L::substitute(c)), "every small letter or a stand-in");
    for (char c = 'A'; c <= 'Z'; ++c)
        check(L::recipe(c) || L::recipe(L::substitute(c)), "every capital or a stand-in");

    // Composition: letters side by side from kInkStart, on the items' baseline.
    const L::Sampler sample = solid;
    const L::Mask n = L::compose("N", sample);
    const L::Recipe &rn = *L::recipe('N');
    check(n.width == L::kInkStart + (rn.x1 - rn.x0) + 3, "width: margin, letter, halo room");
    check(n.at(L::kInkStart, L::kBaseline) == 1.0f && n.at(L::kInkStart - 1, L::kBaseline) == 0.0f, "N starts at the margin");
    check(n.at(L::kInkStart, L::kBaseline + 1) == 0.0f, "N ends on the baseline");
    const L::Mask word = L::compose("New Game", sample);
    check(word.width > n.width + 30, "a space and more letters widen the line");
    const L::Mask digit = L::compose("8", sample);
    check(digit.at(L::kInkStart + 2, L::kBaseline) > 0.5f && digit.at(L::kInkStart + 2, L::kBaseline + 1) < 0.5f,
          "scaled digits sit on the baseline");

    // Halo: dark around the ink, nothing far from it, opaque white ink.
    const L::Label label = L::halo(n);
    const size_t inside = static_cast<size_t>(L::kBaseline * label.width + L::kInkStart);
    check(label.alpha[inside] == 1.0f && label.value[inside] == 1.0f, "ink stays white and opaque");
    const size_t beside = static_cast<size_t>(L::kBaseline * label.width + L::kInkStart - 2);
    check(label.alpha[beside] > 0.1f && label.alpha[beside] <= 0.56f && label.value[beside] == 0.0f, "black halo beside the ink");
    check(label.alpha[0] < 0.05f, "no halo in the far corner");

    // Every text the pages can show fits a shelf.
    const char *texts[] = {"Multiplayer", "New Game (Hard Mode)", "Host Game", "Join Game", "LAN Lobby", "Back",
                           "Hosting on 255.255.255.255", "Hosting on this computer", "Start Game", "Stop Hosting",
                           "Waiting for a guest", "Guest connected", "255.255.(255).255", "Connect",
                           "Connecting", "Searching the network", "That address is not valid", "The multiplayer port is in use",
                           "No game is hosted at that address", "The host did not answer", "Another multiplayer version",
                           "That game already has two players", "The connection was lost",
                           "Desktop-PC  255.255.255.255 (full)", "Desktop-PC  (other version)"};
    for (const char *t : texts)
    {
        const int w = L::compose(t, sample).width;
        if (w > 256)
            std::fprintf(stderr, "  %s: %d texels\n", t, w);
        check(w <= 256, "text fits the atlas width");
    }

    // Packing: widest first, nothing overlaps, too much is left out.
    const auto rects = L::pack({200, 160, 120, 100, 40});
    check(rects[0].w == 200 && rects[1].w == 160 && rects[2].w == 120 && rects[3].w == 100 && rects[4].w == 40, "five labels fit");
    for (size_t i = 0; i < rects.size(); ++i)
        for (size_t j = i + 1; j < rects.size(); ++j)
        {
            const auto &a = rects[i], &b = rects[j];
            check(a.v != b.v || a.u + a.w <= b.u || b.u + b.w <= a.u, "labels do not overlap");
        }
    for (const auto &r : rects)
        check(r.v + r.h <= 256 && r.u + r.w <= 256 && (r.v >= 198 || (r.v == 129 && r.u >= 90)), "only the free rows");
    check(L::pack({256, 256, 256}).back().w == 0, "a fourth full row does not fit");

    // Palette: the nearest colour by premultiplied brightness and coverage.
    std::array<std::array<uint8_t, 4>, 16> palette{};
    for (int i = 0; i < 16; ++i)
        palette[static_cast<size_t>(i)] = {static_cast<uint8_t>(i * 17), static_cast<uint8_t>(i * 17), static_cast<uint8_t>(i * 17), static_cast<uint8_t>(i * 128 / 15)};
    check(L::nearest(palette, 1.0f, 1.0f) == 15 && L::nearest(palette, 0.0f, 0.0f) == 0, "white and clear");

    // 4-bit textures: what is written is read back, swizzled or not, and
    // a swizzled texel lands where the GS reads it.
    for (bool swizzled : {false, true})
    {
        auto ram = texture(swizzled);
        L::Texture4 t;
        check(open(t, ram), "open the NTO2");
        for (uint32_t y = 0; y < 256; y += 7)
            for (uint32_t x = 0; x < 256; x += 3)
                t.set(x, y, static_cast<uint8_t>((x + y) & 15u));
        bool same = true;
        for (uint32_t y = 0; y < 256; y += 7)
            for (uint32_t x = 0; x < 256; x += 3)
                same = same && t.get(x, y) == ((x + y) & 15u);
        check(same, swizzled ? "swizzled texels read back" : "linear texels read back");
        L::write(t, label, {90, 129, label.width, L::kHeight});
        check(t.get(90 + L::kInkStart, 129 + L::kBaseline) == 15, "a label's ink is written white");
        check(t.get(90 + label.width - 1, 129) == 0, "its clear corner is transparent");
    }
    {
        // Swizzled: replay the upload (PSMCT32) and read as PSMT4 like the native renderer.
        auto ram = texture(true);
        L::Texture4 t;
        open(t, ram);
        t.set(17, 200, 9);
        std::vector<uint8_t> gs(0x40000, 0);
        const uint32_t cw = 128, ch = 64;
        for (uint32_t i = 0; i < cw * ch; ++i)
            std::memcpy(&gs[GSPSMCT32::addrPSMCT32(0, 2, i % cw, i / cw)], ram.data() + 0x100 + 0xB0 + i * 4, 4);
        const uint32_t nibble = GSPSMT4::addrPSMT4(0, 4, 17, 200);
        const uint8_t b = gs[nibble >> 1];
        check(((nibble & 1u) ? b >> 4 : b & 15u) == 9u, "swizzled write matches the GS layout");
    }

    // Portuguese: one recipe per character, every letter of the pages' words.
    std::set<char32_t> seenPt;
    for (const L::Recipe &r : L::kRecipesPt)
    {
        check(seenPt.insert(r.c).second, "one Portuguese recipe per character");
        check(r.x0 < r.x1 && r.y0 < r.y1 && r.base >= r.y0 && r.base < r.y1, "Portuguese recipe box and baseline");
    }
    const L::Font &pt = L::kFonts[1];
    for (const char *text : {"Multijogador", "Novo Jogo (Modo Difícil)", "Hospedar Partida", "Entrar em Partida",
                             "Procurar na Rede", "Voltar", "Hospedando em 192.168.101.9", "Hospedando neste computador",
                             "Iniciar Partida", "Parar de Hospedar", "Convidado entrou", "Sem convidado",
                             "Conectar", "Conectando", "(outra versão)", "(cheia)", "Procurando na rede", "Endereço inválido",
                             "A porta de rede está em uso", "Nenhuma partida (firewall?)", "O host não respondeu",
                             "Outra versão do multijogador", "A partida já tem dois jogadores", "A partida foi interrompida"})
        for (char32_t c : L::decode(text))
            check(c == U' ' || L::recipe(pt, c) != nullptr, text);
    // Every row of the Host Game page fits on the shelves, the longest address
    // included, in both languages.
    const L::Sampler solid = [](L::Donor, int, int) { return 1.0f; };
    for (int language = 0; language < 2; ++language)
    {
        const L::Font &font = L::kFonts[language];
        const std::vector<std::string> page = language
            ? std::vector<std::string>{"Hospedando em 192.168.101.255", "Iniciar Partida", "Parar de Hospedar", "Sem convidado", "Convidado entrou"}
            : std::vector<std::string>{"Hosting on 192.168.101.255", "Start Game", "Stop Hosting", "Waiting for a guest", "Guest connected"};
        for (size_t note = 3; note < 5; ++note)
        {
        std::vector<int> widths;
        for (size_t k : {size_t{0}, size_t{1}, size_t{2}, note})
        {
            const std::string &text = page[k];
            widths.push_back(L::halo(L::compose(text, solid, font)).width);
        }
        for (const L::Rect &r : L::pack(widths, {false, true, true, false}))
            check(r.w > 0, language ? "the Portuguese Host Game page fits" : "the English Host Game page fits");
        }
    }
    check(L::pack({200, 100}, {false, true})[1].w == 100 && L::pack({256, 256, 256, 50}, {false, false, false, true})[3].w == 50,
          "items are packed before status lines");
    check(L::decode("ção") == U"ção", "UTF-8 decoding");
    check(L::unaccented(U'ã') == U'a' && L::unaccented(U'Ç') == U'C', "accents fall back to the plain letter");

    if (failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("title lettering: all checks passed");
    return 0;
}
