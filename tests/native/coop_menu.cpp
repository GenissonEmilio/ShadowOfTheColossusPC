// The Multiplayer pages of the title menu: navigation, the address picker,
// joining from Join Game and from the LAN Lobby, and the host page's errors.
// A host runs in a child process on the default port over loopback.
#include "../../PS2Recomp/ps2xRuntime/src/lib/coop/coop_menu.h"

#include <chrono>
#include <cstdio>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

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
    template <typename F>
    bool waitFor(F &&done, int ms)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    }
    std::string selected(const coop_menu::View &v)
    {
        return v.cursor >= 0 && v.cursor < static_cast<int>(v.lines.size()) ? v.lines[static_cast<size_t>(v.cursor)].text : "";
    }
}

int main()
{
    using coop_menu::Input;
    using coop_menu::Page;
    const pid_t child = fork();
    if (child == 0)
    {
        coop::configure({"SCUS-97472", "1.2.41", "Host PC"});
        if (!coop::host())
            _exit(10);
        int guests = 0;
        bool was = false;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (std::chrono::steady_clock::now() < until && guests < 2)
        {
            const bool now = coop::connected();
            guests += now && !was;
            was = now;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        coop::leave();
        _exit(guests == 2 ? 0 : 11);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    coop::configure({"SCES-53326", "0.2.9", "Phone"});

    coop_menu::Menu menu;
    check(!menu.open() && menu.view().lines.empty(), "closed at first");
    menu.show();
    auto v = menu.view();
    check(v.lines.size() == 4 && v.lines[0].text == "Host Game" && v.lines[1].text == "Join Game" &&
              v.lines[2].text == "LAN Lobby" && v.lines[3].text == "Back" && v.cursor == 0,
          "the Multiplayer page");
    menu.press(Input::Up);
    check(selected(menu.view()) == "Back", "Up wraps to Back");
    menu.press(Input::Down);
    check(selected(menu.view()) == "Host Game", "Down wraps to Host Game");
    menu.press(Input::Up);
    menu.press(Input::Confirm);
    check(!menu.open(), "Back closes the page");
    menu.show();
    menu.press(Input::Cancel);
    check(!menu.open(), "Cancel closes the page");

    // Host Game while another program holds the port: the reason is shown.
    menu.show();
    menu.press(Input::Confirm);
    check(menu.page() == Page::Hosting, "Host Game opens the host page");
    v = menu.view();
    check(v.note == "The multiplayer port is in use", "a busy port is explained");
    check(selected(v) == "Start Game", "Start Game selected");
    menu.press(Input::Confirm);
    check(menu.page() == Page::Multiplayer && coop::role() == coop::Role::Off, "a failed host goes back");

    // Join Game: pick 127.0.0.1 and connect.
    menu.setAddress("127.0.0.0");
    menu.press(Input::Down);
    menu.press(Input::Confirm);
    v = menu.view();
    check(menu.page() == Page::Join && v.field == 3 && v.lines[0].text == "127.0.0.0", "Join Game edits the last number");
    menu.press(Input::Up);
    menu.press(Input::Left);
    menu.press(Input::Down);
    menu.press(Input::Up);
    check(menu.view().lines[0].text == "127.0.0.1", "Up and Down change the chosen number");
    menu.press(Input::Left);
    menu.press(Input::Left);
    menu.press(Input::Left);
    check(menu.view().field == 0, "Left stops at the first number");
    menu.press(Input::Confirm);
    v = menu.view();
    check(v.field == -1 && selected(v) == "Connect", "Confirm ends editing on Connect");
    menu.press(Input::Confirm);
    check(menu.view().note == "Connecting", "connecting is shown");
    check(waitFor([&]
                  { menu.update(); return !menu.open(); }, 5000),
          "the page closes once joined");
    check(coop::role() == coop::Role::Guest && coop::connected() && coop::peerName() == "Host PC",
          "joined across editions and releases");
    coop::leave();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // LAN Lobby: the host appears and is joined.
    coop::addLobbyTarget("127.0.0.1");
    menu.show();
    menu.press(Input::Down);
    menu.press(Input::Down);
    menu.press(Input::Confirm);
    check(menu.page() == Page::Lobby && menu.view().note == "Searching the network", "the lobby searches");
    check(waitFor([&]
                  { menu.refreshLobby(); return menu.view().lines.size() == 2; }, 5000),
          "the lobby lists the host");
    v = menu.view();
    check(v.lines[0].text.rfind("Host PC  ", 0) == 0 && v.lines[0].selectable && v.cursor == 0,
          "the host is listed and selected");
    menu.press(Input::Confirm);
    check(waitFor([&]
                  { menu.update(); return !menu.open(); }, 5000),
          "joining from the lobby");
    check(coop::connected(), "joined from the lobby");
    coop::leave();

    int status = 0;
    waitpid(child, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the host saw both joins");

    // Nobody at the address any more: the page stays, with the reason.
    menu.setAddress("127.0.0.1");
    menu.show();
    menu.press(Input::Down);
    menu.press(Input::Confirm); // Join Game, editing the address
    menu.press(Input::Confirm); // done editing: Connect
    menu.press(Input::Confirm); // connect
    check(waitFor([&]
                  { menu.update(); return !menu.view().note.empty() && menu.view().note != "Connecting"; }, 9000),
          "a failed join is explained");
    check(menu.page() == Page::Join && coop::role() == coop::Role::Off, "a failed join stays on the page");
    menu.press(Input::Cancel);
    check(menu.page() == Page::Multiplayer && selected(menu.view()) == "Join Game", "Cancel goes back to Join Game");

    // A network or broadcast address (the phone's prefix ending in .0 or .255)
    // is refused before dialing.
    menu.setAddress("127.0.0.255");
    menu.press(Input::Confirm); // Join Game, editing the address
    menu.press(Input::Confirm); // done editing: Connect
    menu.press(Input::Confirm); // connect
    check(menu.view().note == "That address is not valid" && coop::role() == coop::Role::Off, "x.x.x.255 is refused");
    menu.press(Input::Cancel);

    // The Portuguese disc: the same pages in Portuguese.
    menu.setPortuguese(true);
    menu.press(Input::Cancel);
    menu.show();
    v = menu.view();
    check(v.lines.size() == 4 && v.lines[0].text == "Hospedar Partida" && v.lines[3].text == "Voltar", "Portuguese pages");
    check(coop_menu::errorText(coop::Error::Address, true) == "Endereço inválido", "Portuguese errors");

    if (failures)
    {
        std::fprintf(stderr, "%d menu checks failed\n", failures);
        return 1;
    }
    std::printf("co-op menu checks passed\n");
    return 0;
}
