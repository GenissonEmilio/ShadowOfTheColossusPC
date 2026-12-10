#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sotc::lan {

inline constexpr std::uint16_t DefaultPort = 45172;
using DiscIdentity = std::array<std::uint8_t, 32>;

// The caller supplies the SHA-256 identity from its locally verified disc.
std::optional<DiscIdentity> parseDiscIdentity(std::string_view hex);

enum class Role { Off, Host, Guest };
enum class Status { Off, Waiting, Connecting, Connected, PeerLeft, PeerTimedOut, Incompatible, Error };
enum class Error { None, InvalidConfig, InvalidAddress, InvalidDisc, Socket, Bind, Random };

struct Config {
    Role role = Role::Off;
    std::string address; // Local bind address for Host, remote address for Guest.
    std::uint16_t port = DefaultPort; // A Host may request an ephemeral port with zero.
    DiscIdentity disc{};
};

enum Button : std::uint16_t {
    Jump = 1u << 0, Grip = 1u << 1, Attack = 1u << 2, Aim = 1u << 3,
    Interact = 1u << 4, Dodge = 1u << 5,
};
inline constexpr std::uint16_t InputButtons = Jump | Grip | Attack | Aim | Interact | Dodge;

struct Input {
    float moveX = 0;
    float moveY = 0;
    float lookYaw = 0; // Radians, in [-pi, pi].
    std::uint16_t buttons = 0; // Current held state, using Button bits.
};

enum class Encounter : std::uint8_t { None = 0, Quadratus = 2 };
enum class Phase : std::uint8_t { Idle, Approach, Engaged, Defeated };
enum class Attachment : std::uint8_t { None, Quadratus };

struct ActorPose {
    float x = 0;
    float y = 0;
    float z = 0;
    float yaw = 0; // Radians, in [-pi, pi].
    Attachment attachment = Attachment::None;
};

struct Snapshot {
    Encounter encounter = Encounter::None;
    Phase phase = Phase::Idle;
    std::uint32_t encounterEpoch = 0;
    std::uint16_t progressFlags = 0; // Current host-defined flags for this epoch.
    ActorPose host;
    ActorPose guest;
    ActorPose boss;
    float bossHp = 0;
    float bossMaxHp = 0;
};

// Call from one thread. Construction and Role::Off leave networking off.
class Session {
public:
    using Clock = std::chrono::steady_clock;

    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool start(const Config& config);
    void stop();
    void update(Clock::time_point now = Clock::now());

    Status status() const;
    Error error() const;
    std::uint16_t localPort() const;

    bool setInput(const Input& input);
    bool setSnapshot(const Snapshot& snapshot);
    void clearSnapshot();

    // Copy before calling a mutating method. Stale or disconnected state is absent.
    // Use Input{} to release all controls when remoteInput() is null.
    const Input* remoteInput() const;
    const Snapshot* remoteSnapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sotc::lan
