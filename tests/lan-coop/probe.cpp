#include "lan_coop.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

namespace {
using namespace sotc::lan;
using namespace std::chrono_literals;

// This identity is reserved for this no-ROM probe. It is not a retail disc hash.
constexpr DiscIdentity probeIdentity{'S', 'O', 'T', 'C', '-', 'L', 'A', 'N', '-', 'Q', 'A'};
constexpr std::uint16_t initialSnapshot = 1;
constexpr std::uint16_t acknowledgedSnapshot = 2;

std::optional<std::uint16_t> parsePort(std::string_view text, Role role)
{
    unsigned int port = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), port);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        port > 65535 || (role == Role::Guest && port == 0))
        return std::nullopt;
    return static_cast<std::uint16_t>(port);
}

Snapshot probeSnapshot(std::uint16_t flags)
{
    Snapshot snapshot;
    snapshot.encounter = Encounter::Quadratus;
    snapshot.phase = Phase::Engaged;
    snapshot.encounterEpoch = 1;
    snapshot.progressFlags = flags;
    snapshot.bossHp = 150.f;
    snapshot.bossMaxHp = 200.f;
    return snapshot;
}

bool runHost(Session& session)
{
    if (!session.setSnapshot(probeSnapshot(initialSnapshot)))
        return false;

    const auto deadline = Session::Clock::now() + 25s;
    bool guestSawSnapshot = false;
    while (Session::Clock::now() < deadline)
    {
        session.update();
        if (session.status() == Status::Error || session.status() == Status::PeerTimedOut)
            return false;
        if (const auto* input = session.remoteInput())
        {
            if (guestSawSnapshot && input->buttons == Button::Attack)
                return true;
            if (input->buttons == Button::Grip && !guestSawSnapshot)
            {
                if (!session.setSnapshot(probeSnapshot(acknowledgedSnapshot)))
                    return false;
                guestSawSnapshot = true;
            }
        }
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

bool runGuest(Session& session)
{
    const auto deadline = Session::Clock::now() + 25s;
    auto finish = Session::Clock::time_point::max();
    while (Session::Clock::now() < deadline)
    {
        session.update();
        if (Session::Clock::now() >= finish)
            return true;
        const auto status = session.status();
        if (status == Status::Error || status == Status::Incompatible ||
            (status == Status::PeerTimedOut && finish == Session::Clock::time_point::max()))
            return false;
        if (const auto* snapshot = session.remoteSnapshot())
        {
            if (snapshot->encounter != Encounter::Quadratus ||
                snapshot->phase != Phase::Engaged || snapshot->encounterEpoch != 1 ||
                snapshot->bossHp != 150.f || snapshot->bossMaxHp != 200.f)
                return false;
            Input input;
            if (snapshot->progressFlags == initialSnapshot)
                input.buttons = Button::Grip;
            else if (snapshot->progressFlags == acknowledgedSnapshot)
            {
                input.buttons = Button::Attack;
                if (finish == Session::Clock::time_point::max())
                    finish = Session::Clock::now() + 750ms;
            }
            else
                return false;
            if (!session.setInput(input))
                return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return false;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4 || (std::string_view(argv[1]) != "host" && std::string_view(argv[1]) != "join"))
    {
        std::cerr << "Usage: sotc-lan-probe host <local-ipv4> <udp-port>\n"
                     "       sotc-lan-probe join <host-ipv4> <udp-port>\n";
        return EXIT_FAILURE;
    }

    const Role role = std::string_view(argv[1]) == "host" ? Role::Host : Role::Guest;
    const auto port = parsePort(argv[3], role);
    if (!port)
    {
        std::cerr << "Invalid UDP port\n";
        return EXIT_FAILURE;
    }

    Session session;
    if (!session.start({role, argv[2], *port, probeIdentity}))
    {
        std::cerr << "Could not start LAN probe, error=" << static_cast<int>(session.error()) << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "LAN " << argv[1] << " at " << argv[2] << ':'
              << (role == Role::Host ? session.localPort() : *port)
              << " (synthetic Quadratus state)" << std::endl;

    const bool passed = role == Role::Host ? runHost(session) : runGuest(session);
    if (!passed)
    {
        std::cerr << "LAN probe did not complete, status=" << static_cast<int>(session.status())
                  << ", error=" << static_cast<int>(session.error()) << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: synthetic input and authoritative snapshot round trip\n";
    return EXIT_SUCCESS;
}
