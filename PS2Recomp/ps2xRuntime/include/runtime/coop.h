#pragma once
// LAN co-op session: one host runs the game, one guest joins over TCP.
//
// The host runs both players. The guest's controller reaches the host as the
// second pad, and the host streams its picture (JPEG) and sound (48 kHz PCM)
// back. Discovery for the lobby is a UDP query on the local network; joining
// by address works over any routed network, such as a VPN.
//
// Every function is safe to call from any thread. Networking and the picture
// codec run on their own threads, never on the game or audio threads.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace coop
{
    inline constexpr uint16_t kPort = 45172;          // TCP session
    inline constexpr uint16_t kDiscoveryPort = 45173; // UDP lobby queries
    inline constexpr uint16_t kProtocol = 1;
    inline constexpr int kAudioRate = 48000;          // stereo, signed 16-bit

    enum class Role
    {
        Off,
        Host,
        Guest
    };
    enum class State
    {
        Off,
        Waiting,    // host: listening, nobody joined yet
        Connecting, // guest: dialing or waiting for the host's answer
        Connected,
        Failed      // see error()
    };
    enum class Error
    {
        None,
        Address,       // the address to join is not an IPv4 address or host name
        Listen,        // the session port is in use or blocked
        Refused,       // nobody answered at that address
        Timeout,
        Incompatible,  // the other side speaks another session protocol
        Full,          // the host already has a guest
        Lost           // the other side stopped answering or closed the session
    };

    // What each side shows the other. Only kProtocol must match to play.
    struct Identity
    {
        std::string edition; // "SCUS-97472", "SCES-53326"
        std::string version; // port release, such as "1.2.41"
        std::string name;    // shown in the other player's lobby
    };

    struct LobbyEntry
    {
        std::string name;
        std::string address; // dotted IPv4
        uint16_t port = kPort;
        std::string edition, version;
        bool compatible = false; // same session protocol as us
        bool open = false;       // nobody has joined yet
    };

    // The pad as the PS2 reads it: active-low buttons, analog bytes centred on 0x80.
    struct Pad
    {
        uint16_t buttons = 0xFFFFu;
        uint8_t rx = 0x80, ry = 0x80, lx = 0x80, ly = 0x80;
        bool operator==(const Pad &) const = default;
    };

    // The second player's gauges, sent with the picture: the host's game
    // draws only the first player's.
    struct Status
    {
        bool shown = false; // the second player is in the game
        float life = 0, lifeMax = 0, grip = 0, gripMax = 0, charge = 0;
        bool operator==(const Status &) const = default;
    };

    void configure(const Identity &identity);

    bool host(uint16_t port = kPort);
    bool join(const std::string &address, uint16_t port = kPort);
    void leave();

    Role role();
    State state();
    Error error();
    bool connected();
    std::string peerName();
    int latencyMs(); // round trip, -1 before the first answer

    // The address other players type to join this machine ("" if offline)
    // and the port this machine hosts on (0 when not hosting).
    std::string localAddress();
    uint16_t hostPort();

    // Lobby: hosts that answered on the local network in the last few seconds.
    void startLobby();
    void stopLobby();
    std::vector<LobbyEntry> lobby();
    // Tests and unusual networks: also ask this address (unicast) for hosts.
    void addLobbyTarget(const std::string &address);

    // Host: the guest's controller, released while nobody is connected.
    Pad remotePad();
    // Host: true while a guest is connected and wants pictures.
    bool wantsVideo();
    // Host: offer one picture (RGBA; rows `stride` bytes apart from the top
    // row, negative to walk a bottom-up image). Dropped while the previous
    // one is still being compressed or sent.
    void submitVideo(const uint8_t *rgba, int width, int height, int stride);
    // Host: the mixed game sound, interleaved stereo. Audio thread safe.
    void submitAudio(const int16_t *pcm, size_t frames);

    // Host: the second player's gauges, sent when they change.
    void submitStatus(const Status &status);
    // Guest: the newest gauges from the host (shown false when none).
    Status latestStatus();

    // Guest: this machine's controller, sent to the host as its second pad.
    void sendPad(const Pad &pad);
    // Guest: the newest decoded picture. Returns false if none is newer than
    // `serial`; otherwise fills rgba (width * height * 4) and updates serial.
    bool latestVideo(std::vector<uint8_t> &rgba, int &width, int &height, uint64_t &serial);
    // Guest: the host's sound; fills `frames` stereo frames, silence when
    // nothing arrived. Returns the frames that came from the host.
    size_t readAudio(int16_t *out, size_t frames);
}
