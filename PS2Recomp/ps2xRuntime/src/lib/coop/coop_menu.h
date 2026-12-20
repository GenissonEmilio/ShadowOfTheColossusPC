#pragma once
// The Multiplayer pages of the title menu, apart from how they are drawn:
// a list of lines with a cursor, driven by the pad's directions, Confirm
// and Cancel. The title menu draws them in the game's own lettering.
//
//   Multiplayer   Host Game / Join Game / LAN Lobby / Back
//   Host Game     opens the session; Start Game returns to the title menu
//                 (New Game or Load Game, the session stays open); Stop Hosting
//   Join Game     an address picked octet by octet (Up/Down change the
//                 number, Left/Right pick it, Confirm ends), Connect, Back
//   LAN Lobby     the hosts that answer on this network
//
// Every text fits the title's lettering: letters of the game's small font
// (no j, q, x, Q, X or Z) and at most 256 texels wide.
#include "runtime/coop.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace coop_menu
{
    enum class Page
    {
        Closed,
        Multiplayer,
        Hosting,
        Join,
        Lobby
    };
    enum class Input
    {
        Up,
        Down,
        Left,
        Right,
        Confirm,
        Cancel
    };
    struct Line
    {
        std::string text;
        bool selectable = true;
    };
    struct View
    {
        std::vector<Line> lines;
        int cursor = -1;  // index into lines, -1 when nothing is selectable
        std::string note; // one status line under the list ("" for none)
        int field = -1;   // Join: the octet being changed (0-3)
    };

    inline std::string errorText(coop::Error e)
    {
        switch (e)
        {
        case coop::Error::Address: return "That address is not valid";
        case coop::Error::Listen: return "The multiplayer port is in use";
        case coop::Error::Refused: return "No game is hosted at that address";
        case coop::Error::Timeout: return "The host did not answer";
        case coop::Error::Incompatible: return "Another multiplayer version";
        case coop::Error::Full: return "That game already has two players";
        case coop::Error::Lost: return "The connection was lost";
        case coop::Error::None: break;
        }
        return {};
    }

    class Menu
    {
    public:
        Page page() const { return page_; }
        bool open() const { return page_ != Page::Closed; }

        void show()
        {
            page_ = Page::Multiplayer;
            cursor_ = 0;
            joining_ = editing_ = false;
            message_.clear();
        }

        // The title menu calls this once per frame while a page is open: a
        // guest that got in leaves the menu (it now plays on the host's picture).
        void update()
        {
            if (page_ == Page::Join || page_ == Page::Lobby)
            {
                if (coop::role() == coop::Role::Guest && coop::state() == coop::State::Connected)
                {
                    coop::stopLobby();
                    page_ = Page::Closed;
                    joining_ = false;
                }
                else if (joining_ && coop::state() == coop::State::Failed)
                {
                    joining_ = false;
                    message_ = errorText(coop::error());
                    coop::leave();
                }
            }
        }

        void press(Input input)
        {
            switch (page_)
            {
            case Page::Closed: return;
            case Page::Multiplayer: multiplayer(input); return;
            case Page::Hosting: hosting(input); return;
            case Page::Join: join(input); return;
            case Page::Lobby: lobby(input); return;
            }
        }

        View view() const
        {
            View v;
            switch (page_)
            {
            case Page::Closed:
                return v;
            case Page::Multiplayer:
                v.lines = {{"Host Game"}, {"Join Game"}, {"LAN Lobby"}, {"Back"}};
                v.cursor = cursor_;
                v.note = message_;
                return v;
            case Page::Hosting:
            {
                const std::string address = coop::localAddress();
                v.lines.push_back({address.empty() ? "Hosting on this computer" : "Hosting on " + address, false});
                v.lines.push_back({"Start Game"});
                v.lines.push_back({"Stop Hosting"});
                v.cursor = 1 + cursor_;
                if (coop::state() == coop::State::Failed)
                    v.note = errorText(coop::error());
                else if (coop::connected())
                    v.note = "Second player connected"; // the game's small font has no j
                else
                    v.note = "Waiting for the second player";
                return v;
            }
            case Page::Join:
            {
                v.lines = {{address()}, {"Connect"}, {"Back"}};
                v.cursor = cursor_;
                v.field = editing_ ? field_ : -1;
                v.note = joining_ ? "Connecting" : message_;
                return v;
            }
            case Page::Lobby:
            {
                for (const auto &host : hosts_)
                {
                    std::string text = host.name.substr(0, 10) + "  " + host.address;
                    if (!host.compatible)
                        text = host.name.substr(0, 10) + "  (other version)"; // no room for the address too
                    else if (!host.open)
                        text += " (full)";
                    v.lines.push_back({text, host.compatible && host.open});
                }
                v.lines.push_back({"Back"});
                v.cursor = cursor_;
                v.note = joining_ ? "Connecting" : !message_.empty() ? message_ : hosts_.empty() ? "Searching the network" : "";
                return v;
            }
            }
            return v;
        }

        // Lobby: refresh the list (the title menu calls this about once a second).
        void refreshLobby()
        {
            if (page_ != Page::Lobby)
                return;
            const std::string selected = cursor_ < static_cast<int>(hosts_.size()) ? key(hosts_[static_cast<size_t>(cursor_)]) : "";
            hosts_ = coop::lobby();
            std::sort(hosts_.begin(), hosts_.end(), [](const coop::LobbyEntry &a, const coop::LobbyEntry &b)
                      { return a.name != b.name ? a.name < b.name : a.address < b.address; });
            cursor_ = static_cast<int>(hosts_.size()); // Back, unless the selection is still listed
            for (size_t i = 0; i < hosts_.size(); ++i)
                if (key(hosts_[i]) == selected)
                    cursor_ = static_cast<int>(i);
            if (!selected.empty() || hosts_.empty())
                return;
            for (size_t i = 0; i < hosts_.size(); ++i)
                if (hosts_[i].compatible && hosts_[i].open)
                {
                    cursor_ = static_cast<int>(i);
                    break;
                }
        }

        // Join: starts from this network's prefix, or the last address joined.
        void setAddress(const std::string &text)
        {
            unsigned a = 0, b = 0, c = 0, d = 0;
            if (std::sscanf(text.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4 && a < 256 && b < 256 && c < 256 && d < 256)
                octets_ = {static_cast<int>(a), static_cast<int>(b), static_cast<int>(c), static_cast<int>(d)};
        }
        std::string address() const
        {
            char text[24];
            std::snprintf(text, sizeof(text), "%d.%d.%d.%d", octets_[0], octets_[1], octets_[2], octets_[3]);
            return text;
        }

    private:
        static std::string key(const coop::LobbyEntry &e) { return e.address + ":" + std::to_string(e.port); }

        void move(Input input, int count)
        {
            if (input == Input::Up)
                cursor_ = (cursor_ + count - 1) % count;
            else if (input == Input::Down)
                cursor_ = (cursor_ + 1) % count;
        }

        void multiplayer(Input input)
        {
            message_.clear();
            if (input == Input::Cancel)
            {
                page_ = Page::Closed;
                return;
            }
            if (input != Input::Confirm)
                return move(input, 4);
            switch (cursor_)
            {
            case 0:
                coop::host();
                page_ = Page::Hosting;
                cursor_ = 0;
                break;
            case 1:
                if (octets_ == std::array<int, 4>{0, 0, 0, 0})
                {
                    setAddress(coop::localAddress());
                    octets_[3] = 0;
                }
                page_ = Page::Join;
                cursor_ = 0;
                field_ = 3;
                editing_ = true;
                break;
            case 2:
                coop::startLobby();
                hosts_.clear();
                page_ = Page::Lobby;
                cursor_ = 0;
                break;
            default:
                page_ = Page::Closed;
                break;
            }
        }

        void hosting(Input input)
        {
            if (input == Input::Up || input == Input::Down)
                cursor_ ^= 1;
            else if (input == Input::Confirm && cursor_ == 0 && coop::state() != coop::State::Failed)
                page_ = Page::Closed; // back to the title menu; the session stays open
            else if ((input == Input::Confirm && cursor_ == 1) || input == Input::Cancel ||
                     (input == Input::Confirm && coop::state() == coop::State::Failed))
            {
                coop::leave();
                page_ = Page::Multiplayer;
                cursor_ = 0;
            }
        }

        void join(Input input)
        {
            if (joining_)
            {
                if (input == Input::Cancel)
                {
                    joining_ = false;
                    coop::leave();
                }
                return;
            }
            if (editing_)
            {
                if (input == Input::Left || input == Input::Right)
                    field_ = std::clamp(field_ + (input == Input::Right ? 1 : -1), 0, 3);
                else if (input == Input::Up || input == Input::Down)
                {
                    int &value = octets_[static_cast<size_t>(field_)];
                    value = (value + (input == Input::Up ? 1 : 255)) % 256;
                }
                else
                {
                    editing_ = false;
                    if (input == Input::Confirm)
                        cursor_ = 1; // on to Connect
                }
                return;
            }
            if (input == Input::Cancel || (input == Input::Confirm && cursor_ == 2))
            {
                page_ = Page::Multiplayer;
                cursor_ = 1;
                message_.clear();
                return;
            }
            if (input == Input::Confirm && cursor_ == 0)
            {
                editing_ = true;
                return;
            }
            if (input == Input::Confirm && cursor_ == 1)
            {
                message_.clear();
                joining_ = coop::join(address());
                if (!joining_)
                    message_ = errorText(coop::error());
                return;
            }
            move(input, 3);
        }

        void lobby(Input input)
        {
            const int count = static_cast<int>(hosts_.size()) + 1;
            if (joining_)
            {
                if (input == Input::Cancel)
                {
                    joining_ = false;
                    coop::leave();
                }
                return;
            }
            if (input == Input::Cancel || (input == Input::Confirm && cursor_ == count - 1))
            {
                coop::stopLobby();
                page_ = Page::Multiplayer;
                cursor_ = 2;
                message_.clear();
                return;
            }
            if (input == Input::Confirm)
            {
                const auto &host = hosts_[static_cast<size_t>(cursor_)];
                if (!host.compatible || !host.open)
                    return;
                message_.clear();
                joining_ = coop::join(host.address, host.port);
                if (!joining_)
                    message_ = errorText(coop::error());
                return;
            }
            move(input, count);
        }

        Page page_ = Page::Closed;
        int cursor_ = 0;
        int field_ = 3;
        bool joining_ = false, editing_ = false;
        std::string message_;
        std::array<int, 4> octets_{0, 0, 0, 0};
        std::vector<coop::LobbyEntry> hosts_;
    };
}
