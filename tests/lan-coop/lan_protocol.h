#pragma once

#include "lan_coop.h"

#include <cstddef>
#include <variant>

namespace sotc::lan::detail {

inline constexpr std::uint16_t ProtocolVersion = 1;
inline constexpr std::size_t MaxDatagram = 128;

enum class Message : std::uint8_t {
    Hello = 1, Challenge, Confirm, Accept, Reject, Heartbeat, Controls, State, Leave,
};

struct Header {
    Message kind = Message::Heartbeat;
    std::uint16_t version = ProtocolVersion;
    std::uint64_t guestToken = 0;
    std::uint64_t hostToken = 0;
    std::uint32_t sequence = 0;
};

using Payload = std::variant<std::monostate, DiscIdentity, Input, Snapshot>;

struct MessageData {
    Header header;
    Payload payload;
};

struct Datagram {
    std::array<std::uint8_t, MaxDatagram> bytes{};
    std::size_t size = 0;
};

bool validDisc(const DiscIdentity& disc);
bool validInput(const Input& input);
bool validSnapshot(const Snapshot& snapshot);
bool sequenceNewer(std::uint32_t candidate, std::uint32_t previous);
std::optional<Datagram> encode(const MessageData& message);
std::optional<MessageData> decode(const std::uint8_t* bytes, std::size_t size);

} // namespace sotc::lan::detail
