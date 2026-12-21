#pragma once
// LAN co-op, SCUS-97472 only: the title menu's Multiplayer item and pages,
// drawn by the game's own sprite menu.
//
// The title menu (titlemenu, the SPRITE_TITLE script's function) shows one of
// two layers of the SPRMENU US_TITLE_LAYOUT: TITLE_LAYOUT (New Game, Load
// Game, Options) or, once the game has been finished, TITLE_LAYOUT2 (New
// Game, New Game "(Hard Mode)", Load Game, Options): nine parts, five of them
// lines of text. The title always gets TITLE_LAYOUT2 here, and its five text
// parts are given new rows:
//
//   not finished   New Game / Load Game / Multiplayer / Options
//   finished       New Game / New Game (Hard Mode) / Load Game / Multiplayer / Options
//
// The rows keep the original look because the sprite menu still draws them:
// same position rule (left edge 30, 21 texels apart, the last at 161.5), the
// ▶ cursor, the selection's glow and the wrap at either end. New words are
// written into empty rows of load_title_font2_us (sotc_title_lettering.h).
//
// Multiplayer opens coop_menu::Menu's pages in the same rows: Host Game, Join
// Game, LAN Lobby, Back; then the Hosting, Join and Lobby pages, with a status
// line. While a page is open the title menu's own input is off and this file
// reads the pad: Up/Down move, Left/Right change an address, ✕ or START
// confirm, ○ or △ go back. Back returns to the title with the cursor on
// Multiplayer; Start Game returns with the session open (New Game or Load
// Game then starts the game for both players).
//
// SOTC_COOP_TITLE=0 leaves the title menu as it was.
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "sotc_title_lettering.h"

#if !defined(PLATFORM_VITA)
#include "../../PS2Recomp/ps2xRuntime/src/lib/coop/coop_menu.h"
#include "runtime/coop.h"
#include "runtime/host_menu.h"
#endif

#include <chrono>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

void sotcNativeTexturesRewritten(); // sotc_native.cpp

namespace sotc_coop_title
{
#if !defined(PLATFORM_VITA)
    using Fn = PS2Runtime::RecompiledFunction;
    namespace L = sotc_title_lettering;

    constexpr uint32_t kGetGameClear = 0x0114A300u;  // mcGetGameClearFlag
    constexpr uint32_t kGameClear = 0x0118D620u;     // its flag
    constexpr uint32_t kTitleAsksClear = 0x01403638u; // titlemenu's call returns here
    constexpr uint32_t kMenuUpdate = 0x0110F9D0u;    // the sprite menu class's update (+0x28)
    constexpr uint32_t kCallback = 0x01403904u;      // padding after titlemenu: Multiplayer's callback
    constexpr uint32_t kTitleLayout2 = 0x0146BE88u;  // "TITLE_LAYOUT2"
    constexpr uint32_t kNewFile = 0x01403908u, kNewFileHard = 0x01403940u, kLoadFile = 0x01403978u, kOptions = 0x014039B8u;
    constexpr uint32_t kTitleActive = 0x01466DB4u, kTitleBusy = 0x01466DB8u, kTitleInput = 0x01466DC0u;
    constexpr uint32_t kPad = 0x0118D680u; // +8 pressed this frame, +0x10 repeated

    // A part of the SPRMENU (0x80 bytes).
    constexpr uint32_t kPartType = 0x10u, kPartMenuId = 0x14u, kPartLink = 0x18u, kPartCursor = 0x74u, kPartX = 0x1Cu, kPartY = 0x20u, kPartUv = 0x2Cu,
                       kPartColour = 0x3Cu, kPartCallback = 0x5Cu, kPartSize = 0x80u;
    constexpr float kLeft = -226.0f, kBottomRow = 161.5f, kRowStep = 21.0f;

    enum Slot
    {
        NewGame,
        NewGameHard,
        HardLabel,
        LoadGame,
        Options,
        SlotCount
    };

    struct State
    {
        uint8_t *ram = nullptr;
        uint32_t menu = 0;    // the title's sprite menu object
        uint32_t layer = 0;   // TITLE_LAYOUT2's descriptor
        uint32_t entry = 0;   // its entry in the sprite menu's layers (cursor state)
        std::array<uint32_t, SlotCount> part{};
        std::array<std::array<uint8_t, kPartSize>, SlotCount> original{};
        bool ready = false, cleared = false;
        bool portuguese = false; // the Portuguese disc's atlas (its words and letters)
        int multiplayerId = 2;
        coop_menu::Menu pages;
        coop_menu::Page lastPage = coop_menu::Page::Closed;
        std::string shown; // what the parts show now
        uint32_t frames = 0;
    };
    inline State &state()
    {
        static State s;
        return s;
    }
    inline Fn &originalUpdate()
    {
        static Fn f = nullptr;
        return f;
    }

    inline bool enabled()
    {
        static const bool on = []
        {
            const char *v = std::getenv("SOTC_COOP_TITLE");
            return !v || std::strcmp(v, "0") != 0;
        }();
        return on;
    }
    // SOTC_COOP_TITLE_CLEARED=1 (tests): lay the title out as if the game had been finished.
    inline bool testCleared()
    {
        const char *v = std::getenv("SOTC_COOP_TITLE_CLEARED");
        return v && std::strcmp(v, "1") == 0;
    }

    template <typename T = uint32_t>
    T get(const uint8_t *ram, uint32_t address)
    {
        T v;
        std::memcpy(&v, ram + address, sizeof(v));
        return v;
    }
    template <typename T>
    void put(uint8_t *ram, uint32_t address, T value)
    {
        std::memcpy(ram + address, &value, sizeof(value));
    }
    inline bool valid(uint32_t a, uint32_t size) { return a >= 0x00100000u && a <= PS2_RAM_SIZE - size; }

    // MakeStrHashValue: the even characters, then the odd ones.
    constexpr uint32_t nameHash(std::string_view name)
    {
        uint32_t hash = 0;
        for (size_t parity = 0; parity < 2; ++parity)
            for (size_t i = parity; i < name.size(); i += 2)
                hash = 77u * hash + static_cast<uint32_t>(name[i] - '-');
        return hash;
    }
    static_assert(nameHash("TITLE_LAYOUT2") == 0x33B7EF50u && nameHash("TITLE_LOAD2") == 0xE9D050CCu);

    // A texture by its name: the NTO2 header that follows the name.
    inline uint32_t findTexture(const uint8_t *ram, std::string_view name)
    {
        static std::array<uint32_t, L::DonorCount> cache{};
        size_t slot = 0;
        while (slot < L::kDonorNames.size() && L::kDonorNames[slot] != name)
            ++slot;
        const auto check = [&](uint32_t header)
        {
            if (!header || !valid(header, 0x40u) || std::memcmp(ram + header, "NTO2", 4) != 0)
                return false;
            const char *start = reinterpret_cast<const char *>(ram + header - 0x30u);
            return std::string_view(start, 0x30u).find(name) != std::string_view::npos;
        };
        if (slot < cache.size() && check(cache[slot]))
            return cache[slot];
        const std::string_view all(reinterpret_cast<const char *>(ram), PS2_RAM_SIZE);
        for (size_t at = all.find(name); at != std::string_view::npos; at = all.find(name, at + 1))
            for (uint32_t header = static_cast<uint32_t>((at + name.size() + 3u) & ~3u); header < at + 0x40u; header += 4u)
                if (check(header))
                {
                    if (slot < cache.size())
                        cache[slot] = header;
                    return header;
                }
        return 0;
    }

    inline bool openTexture(uint8_t *ram, L::Donor donor, L::Texture4 &t)
    {
        const uint32_t header = findTexture(ram, L::kDonorNames[donor]);
        return header && t.open(ram, header, [](uint32_t bw, uint32_t x, uint32_t y) { return GSPSMCT32::addrPSMCT32(0, bw, x, y); },
                                [](uint32_t bw, uint32_t x, uint32_t y) { return GSPSMT4::addrPSMT4(0, bw, x, y); });
    }

    // One row of the title's text.
    struct Row
    {
        Slot slot;
        std::string text;      // new lettering, or "" to keep the part's own picture
        bool item = true;      // selectable (else a status line)
        uint32_t callback = 0; // for an item: 0 keeps the part's own
    };

    // Puts the rows on the parts: the last row at 161.5, each one 21 above the
    // next; the parts left over are moved off the screen.
    inline bool layOut(State &s, const std::vector<Row> &rows)
    {
        uint8_t *ram = s.ram;
        std::array<L::Texture4, L::DonorCount> donors;
        if (!openTexture(ram, L::LoadTitle, donors[L::LoadTitle]))
            return false;
        const L::Font *font = L::fontFor(donors[L::LoadTitle]);
        if (!font)
        {
            std::fprintf(stderr, "[coop-title] load_title_font2_us %08x is not a known disc's\n", L::fingerprint(donors[L::LoadTitle]));
            return false;
        }
        for (int d = 1; d < L::DonorCount; ++d)
            if (L::uses(*font, static_cast<L::Donor>(d)) && !openTexture(ram, static_cast<L::Donor>(d), donors[static_cast<size_t>(d)]))
                return false;
        const L::Sampler sample = [&](L::Donor d, int x, int y)
        { return donors[d].ink(static_cast<uint32_t>(x), static_cast<uint32_t>(y)); };
        std::vector<L::Label> labels(rows.size());
        std::vector<int> widths(rows.size(), 0);
        for (size_t i = 0; i < rows.size(); ++i)
            if (!rows[i].text.empty())
            {
                labels[i] = L::halo(L::compose(rows[i].text, sample, *font));
                widths[i] = labels[i].width;
            }
        // The items come first: a status line is the one left out.
        std::vector<bool> items(rows.size());
        for (size_t i = 0; i < rows.size(); ++i)
            items[i] = rows[i].item;
        const std::vector<L::Rect> rects = L::pack(widths, items);
        for (size_t i = 0; i < rows.size(); ++i)
            if (widths[i] && !rects[i].w)
                std::fprintf(stderr, "[coop-title] no room for \"%s\" (%d pixels)\n", rows[i].text.c_str(), widths[i]);
        L::Texture4 &atlas = donors[L::LoadTitle];
        for (const auto &shelf : L::kShelves)
            L::clear(atlas, shelf);

        std::array<bool, SlotCount> used{};
        int id = 0;
        const int n = static_cast<int>(rows.size());
        for (int i = 0; i < n; ++i)
        {
            const Row &row = rows[static_cast<size_t>(i)];
            const uint32_t p = s.part[row.slot];
            used[row.slot] = true;
            std::memcpy(ram + p, s.original[row.slot].data(), kPartSize);
            float u = get<float>(ram, p + kPartUv), v = get<float>(ram, p + kPartUv + 4u), w = get<float>(ram, p + kPartUv + 8u);
            if (!row.text.empty())
            {
                const L::Rect &r = rects[static_cast<size_t>(i)];
                L::write(atlas, labels[static_cast<size_t>(i)], r);
                u = static_cast<float>(r.u);
                v = static_cast<float>(r.v);
                w = static_cast<float>(r.w);
                put<float>(ram, p + kPartUv, u);
                put<float>(ram, p + kPartUv + 4u, v);
                put<float>(ram, p + kPartUv + 8u, w);
                put<float>(ram, p + kPartUv + 12u, static_cast<float>(L::kHeight));
            }
            put<float>(ram, p + kPartX, kLeft + w * 0.5f);
            put<float>(ram, p + kPartY, kBottomRow - kRowStep * static_cast<float>(n - 1 - i));
            put<int32_t>(ram, p + kPartType, row.item ? 2 : 0);
            // Status lines a little dimmer than the selected item.
            put<float>(ram, p + kPartColour + 12u, row.item ? 128.0f : 88.0f);
            put<int32_t>(ram, p + kPartMenuId, row.item ? id++ : -1);
            if (row.item)
            {
                // The "(Hard Mode)" label links to its item and has no cursor
                // settings: give it those of the title's items (link none,
                // cursor 5, shown 1), or the cursor is not drawn on it.
                put<int32_t>(ram, p + kPartLink, -1);
                put<int32_t>(ram, p + kPartCursor, 5);
                put<int32_t>(ram, p + kPartCursor + 4u, 1);
            }
            if (row.callback)
                put<uint32_t>(ram, p + kPartCallback, row.callback);
            if (!row.item)
                put<uint32_t>(ram, p + kPartCallback, 0u);
        }
        for (int slot = 0; slot < SlotCount; ++slot)
            if (!used[static_cast<size_t>(slot)])
            {
                const uint32_t p = s.part[static_cast<size_t>(slot)];
                std::memcpy(ram + p, s.original[static_cast<size_t>(slot)].data(), kPartSize);
                put<int32_t>(ram, p + kPartType, 0);
                put<int32_t>(ram, p + kPartMenuId, -1);
                put<uint32_t>(ram, p + kPartCallback, 0u);
                put<float>(ram, p + kPartY, 600.0f); // below the screen
            }
        // The layer's item count (its +0x38, bits 0-8): the cursor wraps there.
        if (s.entry)
            put<uint32_t>(ram, s.entry + 0x38u, (get(ram, s.entry + 0x38u) & ~0x1FFu) | (static_cast<uint32_t>(id) & 0x1FFu));
        sotcNativeTexturesRewritten();
        return true;
    }

    // The selected item of the title's layer (the sprite menu keeps it in its layer's +0x38, bits 11-20).
    inline uint32_t layerState(const State &s)
    {
        const uint32_t m = s.menu + 0x90u;
        const int32_t layer = get<int32_t>(s.ram, m + 0xCu);
        const uint32_t layers = get(s.ram, m + 4u);
        return layer < 0 || !valid(layers, 0x44u) ? 0u : layers + static_cast<uint32_t>(layer) * 0x44u;
    }
    inline int selected(const State &s)
    {
        const uint32_t l = layerState(s);
        return l ? static_cast<int32_t>(get(s.ram, l + 0x38u) << 11) >> 22 : -1;
    }
    inline void select(const State &s, int id)
    {
        if (const uint32_t l = layerState(s))
            put<uint32_t>(s.ram, l + 0x38u, (get(s.ram, l + 0x38u) & 0xFFE007FFu) | ((static_cast<uint32_t>(id) & 0x3FFu) << 11));
    }

    inline void showTitle(State &s, int cursor)
    {
        std::vector<Row> rows{{NewGame, ""}};
        if (s.cleared)
            rows.push_back({NewGameHard, s.portuguese ? "Novo Jogo (Modo Difícil)" : "New Game (Hard Mode)"});
        rows.push_back({LoadGame, ""});
        rows.push_back({s.cleared ? HardLabel : NewGameHard, s.portuguese ? "Multijogador" : "Multiplayer", true, kCallback});
        rows.push_back({Options, ""});
        s.multiplayerId = s.cleared ? 3 : 2;
        s.shown.clear();
        if (!layOut(s, rows))
        {
            // The lettering's textures are missing: the title stays as the game made it.
            std::fprintf(stderr, "[coop-title] font textures not found: Multiplayer left out\n");
            for (int slot = 0; slot < SlotCount; ++slot)
                std::memcpy(s.ram + s.part[static_cast<size_t>(slot)], s.original[static_cast<size_t>(slot)].data(), kPartSize);
            return;
        }
        if (cursor >= 0)
            select(s, cursor);
    }

    // The page's lines as rows: at most four lines (scrolled around the
    // cursor) and the status line.
    inline void showPage(State &s, const coop_menu::View &v)
    {
        std::string key;
        std::vector<Row> rows;
        const int count = static_cast<int>(v.lines.size());
        const int shown = std::min(count, v.note.empty() ? 5 : 4);
        int first = 0;
        if (v.cursor >= shown)
            first = v.cursor - shown + 1;
        static constexpr std::array<Slot, SlotCount> order{NewGame, NewGameHard, LoadGame, HardLabel, Options};
        int cursorId = -1, id = 0;
        for (int i = first; i < first + shown; ++i)
        {
            const auto &line = v.lines[static_cast<size_t>(i)];
            std::string text = line.text;
            if (i == 0 && v.field >= 0)
            {
                // Join: the number being changed in parentheses.
                std::vector<std::string> parts;
                size_t start = 0;
                for (size_t dot = text.find('.'); ; dot = text.find('.', start))
                {
                    parts.push_back(text.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
                    if (dot == std::string::npos)
                        break;
                    start = dot + 1;
                }
                text.clear();
                for (size_t k = 0; k < parts.size(); ++k)
                    text += (k ? "." : "") + (static_cast<int>(k) == v.field ? "(" + parts[k] + ")" : parts[k]);
            }
            if (line.selectable && i == v.cursor)
                cursorId = id;
            if (line.selectable)
                ++id;
            rows.push_back({order[rows.size()], text, line.selectable, line.selectable ? kCallback : 0u});
            key += text + (line.selectable ? "\1" : "\2");
        }
        if (!v.note.empty())
        {
            rows.push_back({order[rows.size()], v.note, false});
            key += v.note;
        }
        if (key != s.shown)
        {
            s.shown = key;
            layOut(s, rows);
        }
        select(s, cursorId);
    }

    inline void closePages(State &s, coop_menu::Page from)
    {
        put<int32_t>(s.ram, kTitleInput, 1);
        // Back from the Multiplayer page: on Multiplayer. Start Game, or a
        // guest that got in: on New Game (Load Game for a host is one press away).
        showTitle(s, from == coop_menu::Page::Multiplayer ? s.multiplayerId : 0);
    }

    // titlemenu asks once which layer to show: the parts are rewritten then,
    // before it selects the layer and its default item.
    inline void getGameClear(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t cleared = get(rdram, kGameClear);
        SET_GPR_U32(ctx, 2, cleared);
        ctx->pc = GPR_U32(ctx, 31);
        if (GPR_U32(ctx, 31) != kTitleAsksClear || !enabled() ||
            std::memcmp(rdram + kTitleLayout2, "TITLE_LAYOUT2", 14) != 0)
            return;
        State &s = state();
        s.ready = false;
        s.ram = rdram;
        s.menu = GPR_U32(ctx, 18); // titlemenu's s2: the sprite menu
        const auto fail = [](const char *why) { std::fprintf(stderr, "[coop-title] title menu left as it was: %s\n", why); };
        if (!valid(s.menu, 0xA0u) || rdram[s.menu + 8u] != 0x21u)
            return fail("no sprite menu");
        const uint32_t layers = get(rdram, s.menu + 0x94u), count = get(rdram, s.menu + 0x98u);
        // TITLE_LAYOUT2 among the menu's layers: each refers to its layer
        // entry in the SPRMENU (+4: the name's MakeStrHashValue), which points
        // back (+0, low 18 bits) to a pointer to the layer's descriptor.
        s.layer = s.entry = 0;
        for (uint32_t i = 0; i < count && i < 16u && valid(layers + i * 0x44u, 0x44u); ++i)
        {
            const uint32_t entry = get(rdram, layers + i * 0x44u);
            if (!valid(entry, 8u) || get(rdram, entry + 4u) != nameHash("TITLE_LAYOUT2"))
                continue;
            const uint32_t back = entry - (get(rdram, entry) & 0x3FFFFu);
            if (valid(back, 4u) && valid(get(rdram, back), 0x14u))
            {
                s.layer = get(rdram, back);
                s.entry = layers + i * 0x44u;
            }
        }
        if (!s.layer || get(rdram, s.layer + 0xCu) != 9u)
            return fail("no TITLE_LAYOUT2 of nine parts");
        // Its parts by their callbacks and types.
        s.part.fill(0);
        const uint32_t first = get(rdram, s.layer + 0x10u);
        for (uint32_t i = 0; i < 9u; ++i)
        {
            const uint32_t p = first + i * kPartSize;
            if (!valid(p, kPartSize))
                return fail("parts out of memory");
            const uint32_t callback = get(rdram, p + kPartCallback), type = get(rdram, p + kPartType);
            const int slot = callback == kNewFile ? NewGame : callback == kNewFileHard ? NewGameHard :
                             callback == kLoadFile ? LoadGame : callback == kOptions ? Options : type == 3u ? HardLabel : -1;
            if (slot >= 0)
            {
                if (s.part[static_cast<size_t>(slot)])
                    return fail("a part twice"); // TITLE_LAYOUT2 already changed: it is reloaded with the title
                s.part[static_cast<size_t>(slot)] = p;
                std::memcpy(s.original[static_cast<size_t>(slot)].data(), rdram + p, kPartSize);
            }
        }
        for (uint32_t p : s.part)
            if (!p)
                return fail("a part is missing");
        // The words follow the disc's own: its atlas tells English from Portuguese.
        L::Texture4 atlas;
        if (!openTexture(rdram, L::LoadTitle, atlas))
            return fail("no load_title_font2_us");
        const L::Font *font = L::fontFor(atlas);
        if (!font)
        {
            std::fprintf(stderr, "[coop-title] load_title_font2_us %08x is not a known disc's\n", L::fingerprint(atlas));
            return fail("unknown lettering: Multiplayer left out");
        }
        s.portuguese = font->language == L::Language::Portuguese;
        s.cleared = cleared != 0u || testCleared();
        s.pages = coop_menu::Menu{};
        s.pages.setPortuguese(s.portuguese);
        s.lastPage = coop_menu::Page::Closed;
        s.ready = true;
        showTitle(s, -1);
        SET_GPR_U32(ctx, 2, 1u); // TITLE_LAYOUT2, whatever the save says
        std::fprintf(stderr, "[coop-title] Multiplayer added to the title menu (%s, %s)\n", s.cleared ? "finished game" : "new game",
                     s.portuguese ? "Portuguese" : "English");
    }

    // Multiplayer, and every item of the pages, confirmed by the sprite menu.
    inline void callback(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = GPR_U32(ctx, 31);
        State &s = state();
        if (!s.ready || s.pages.open())
            return;
        s.pages.show();
        s.lastPage = s.pages.page();
        put<int32_t>(s.ram, kTitleInput, 0);
        showPage(s, s.pages.view());
    }

    inline void update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        State &s = state();
        if (ctx->pc == kMenuUpdate && s.ready && GPR_U32(ctx, 4) == s.menu && get(rdram, kTitleActive) == 1u)
        {
            hostmenu::settings().titleMenuSeenMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
            if (s.pages.open())
            {
                const uint16_t pressed = get<uint16_t>(rdram, kPad + 8u), repeat = get<uint16_t>(rdram, kPad + 0x10u);
                const auto press = [&](coop_menu::Input input) { s.pages.press(input); };
                if (get<uint32_t>(rdram, kTitleBusy) == 0u)
                {
                    if (repeat & 0x1000u) press(coop_menu::Input::Up);
                    if (repeat & 0x4000u) press(coop_menu::Input::Down);
                    if (repeat & 0x8000u) press(coop_menu::Input::Left);
                    if (repeat & 0x2000u) press(coop_menu::Input::Right);
                    if (pressed & 0x0840u) press(coop_menu::Input::Confirm);
                    if (pressed & 0x0030u) press(coop_menu::Input::Cancel);
                }
                s.pages.update();
                if (++s.frames % 30u == 0u)
                    s.pages.refreshLobby();
                if (!s.pages.open())
                    closePages(s, s.lastPage);
                else
                {
                    put<int32_t>(rdram, kTitleInput, 0);
                    showPage(s, s.pages.view());
                }
                s.lastPage = s.pages.page();
            }
        }
        originalUpdate()(rdram, ctx, runtime);
    }

    inline void install(PS2Runtime &runtime)
    {
        if (!enabled() || !runtime.hasFunction(kGetGameClear) || !runtime.hasFunction(kMenuUpdate))
            return;
        originalUpdate() = runtime.lookupFunction(kMenuUpdate);
        runtime.registerFunction(kGetGameClear, getGameClear);
        runtime.registerFunction(kMenuUpdate, update);
        runtime.registerFunction(kCallback, callback);
        std::fprintf(stderr, "[coop-title] title menu hooks installed\n");
    }
#else
    inline void install(PS2Runtime &) {}
#endif
} // namespace sotc_coop_title
