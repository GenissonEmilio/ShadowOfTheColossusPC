#include "lan_protocol.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace sotc::lan {
namespace {

int hexDigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

} // namespace

std::optional<DiscIdentity> parseDiscIdentity(std::string_view hex)
{
    DiscIdentity disc{};
    if (hex.size() != disc.size() * 2)
        return std::nullopt;
    for (std::size_t i = 0; i < disc.size(); ++i) {
        const int high = hexDigit(hex[i * 2]);
        const int low = hexDigit(hex[i * 2 + 1]);
        if (high < 0 || low < 0)
            return std::nullopt;
        disc[i] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return detail::validDisc(disc) ? std::optional<DiscIdentity>{disc} : std::nullopt;
}

namespace detail {
namespace {

constexpr std::uint32_t Magic = 0x534f5443; // SOTC
constexpr float Pi = 3.14159265358979323846f;
constexpr float MaxPosition = 1.0e8f;
constexpr float MaxHp = 1.0e9f;
constexpr std::size_t HeaderSize = 28;
constexpr std::size_t PoseSize = 17;
constexpr std::size_t SnapshotSize = 16 + 3 * PoseSize;
constexpr std::size_t InputSize = 14;
static_assert(HeaderSize + SnapshotSize <= MaxDatagram);
static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);

struct Writer {
    Datagram packet;

    template <class T>
    void put(T value)
    {
        for (std::size_t i = sizeof(T); i > 0; --i)
            packet.bytes[packet.size++] = static_cast<std::uint8_t>(value >> ((i - 1) * 8));
    }

    void real(float value)
    {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        put(bits);
    }
};

struct Reader {
    const std::uint8_t* next;

    // Each message checks its exact wire length before reading its fields.
    template <class T>
    T get()
    {
        T value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i)
            value = static_cast<T>((value << 8) | *next++);
        return value;
    }

    float real()
    {
        const auto bits = get<std::uint32_t>();
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
};

bool bounded(float value, float limit)
{
    return value >= -limit && value <= limit;
}

bool validPose(const ActorPose& pose)
{
    return bounded(pose.x, MaxPosition) && bounded(pose.y, MaxPosition) &&
           bounded(pose.z, MaxPosition) && bounded(pose.yaw, Pi) &&
           pose.attachment <= Attachment::Quadratus;
}

void putPose(Writer& writer, const ActorPose& pose)
{
    writer.real(pose.x);
    writer.real(pose.y);
    writer.real(pose.z);
    writer.real(pose.yaw);
    writer.put(static_cast<std::uint8_t>(pose.attachment));
}

ActorPose getPose(Reader& reader)
{
    return {reader.real(), reader.real(), reader.real(), reader.real(),
            static_cast<Attachment>(reader.get<std::uint8_t>())};
}

bool validHeader(const Header& header)
{
    if (!header.guestToken || !header.version)
        return false;
    switch (header.kind) {
    case Message::Hello:
    case Message::Reject:
        return header.hostToken == 0 && header.sequence == 0;
    case Message::Challenge:
    case Message::Confirm:
    case Message::Accept:
        return header.hostToken != 0 && header.sequence == 0;
    case Message::Heartbeat:
    case Message::Controls:
    case Message::State:
    case Message::Leave:
        return header.hostToken != 0;
    }
    return false;
}

std::size_t payloadSize(Message kind)
{
    switch (kind) {
    case Message::Hello:
    case Message::Challenge:
    case Message::Confirm:
    case Message::Accept:
    case Message::Reject:
        return DiscIdentity{}.size();
    case Message::Heartbeat:
    case Message::Leave:
        return 0;
    case Message::Controls:
        return InputSize;
    case Message::State:
        return SnapshotSize;
    }
    return 0; // Unknown values are rejected by validHeader.
}

} // namespace

bool validDisc(const DiscIdentity& disc)
{
    return std::any_of(disc.begin(), disc.end(), [](std::uint8_t byte) { return byte != 0; });
}

bool validInput(const Input& input)
{
    return bounded(input.moveX, 1) && bounded(input.moveY, 1) &&
           bounded(input.lookYaw, Pi) && (input.buttons & ~InputButtons) == 0;
}

bool validSnapshot(const Snapshot& snapshot)
{
    return (snapshot.encounter == Encounter::None || snapshot.encounter == Encounter::Quadratus) &&
           snapshot.phase <= Phase::Defeated && validPose(snapshot.host) &&
           validPose(snapshot.guest) && validPose(snapshot.boss) &&
           snapshot.bossHp >= 0 && snapshot.bossHp <= snapshot.bossMaxHp &&
           snapshot.bossMaxHp <= MaxHp;
}

bool sequenceNewer(std::uint32_t candidate, std::uint32_t previous)
{
    const auto delta = candidate - previous;
    return delta != 0 && delta < 0x80000000u;
}

std::optional<Datagram> encode(const MessageData& message)
{
    const auto& header = message.header;
    if (!validHeader(header))
        return std::nullopt;

    Writer writer;
    writer.put(Magic);
    writer.put(header.version);
    writer.put(static_cast<std::uint8_t>(header.kind));
    writer.put(std::uint8_t{0});
    writer.put(header.guestToken);
    writer.put(header.hostToken);
    writer.put(header.sequence);

    switch (header.kind) {
    case Message::Hello:
    case Message::Challenge:
    case Message::Confirm:
    case Message::Accept:
    case Message::Reject: {
        const auto* disc = std::get_if<DiscIdentity>(&message.payload);
        if (!disc || !validDisc(*disc))
            return std::nullopt;
        for (auto byte : *disc)
            writer.put(byte);
        break;
    }
    case Message::Controls: {
        const auto* input = std::get_if<Input>(&message.payload);
        if (!input || !validInput(*input))
            return std::nullopt;
        writer.real(input->moveX);
        writer.real(input->moveY);
        writer.real(input->lookYaw);
        writer.put(input->buttons);
        break;
    }
    case Message::State: {
        const auto* snapshot = std::get_if<Snapshot>(&message.payload);
        if (!snapshot || !validSnapshot(*snapshot))
            return std::nullopt;
        writer.put(static_cast<std::uint8_t>(snapshot->encounter));
        writer.put(static_cast<std::uint8_t>(snapshot->phase));
        writer.put(snapshot->encounterEpoch);
        writer.put(snapshot->progressFlags);
        putPose(writer, snapshot->host);
        putPose(writer, snapshot->guest);
        putPose(writer, snapshot->boss);
        writer.real(snapshot->bossHp);
        writer.real(snapshot->bossMaxHp);
        break;
    }
    case Message::Heartbeat:
    case Message::Leave:
        if (!std::holds_alternative<std::monostate>(message.payload))
            return std::nullopt;
        break;
    }
    return writer.packet;
}

std::optional<MessageData> decode(const std::uint8_t* bytes, std::size_t size)
{
    if (!bytes || size < HeaderSize || size > MaxDatagram)
        return std::nullopt;

    Reader reader{bytes};
    if (reader.get<std::uint32_t>() != Magic)
        return std::nullopt;
    MessageData message;
    auto& header = message.header;
    header.version = reader.get<std::uint16_t>();
    header.kind = static_cast<Message>(reader.get<std::uint8_t>());
    if (reader.get<std::uint8_t>() != 0)
        return std::nullopt;
    header.guestToken = reader.get<std::uint64_t>();
    header.hostToken = reader.get<std::uint64_t>();
    header.sequence = reader.get<std::uint32_t>();
    if (!validHeader(header) || size != HeaderSize + payloadSize(header.kind))
        return std::nullopt;

    switch (header.kind) {
    case Message::Hello:
    case Message::Challenge:
    case Message::Confirm:
    case Message::Accept:
    case Message::Reject: {
        DiscIdentity disc;
        for (auto& byte : disc)
            byte = reader.get<std::uint8_t>();
        if (!validDisc(disc))
            return std::nullopt;
        message.payload = disc;
        break;
    }
    case Message::Controls: {
        const Input input{reader.real(), reader.real(), reader.real(), reader.get<std::uint16_t>()};
        if (!validInput(input))
            return std::nullopt;
        message.payload = input;
        break;
    }
    case Message::State: {
        Snapshot snapshot;
        snapshot.encounter = static_cast<Encounter>(reader.get<std::uint8_t>());
        snapshot.phase = static_cast<Phase>(reader.get<std::uint8_t>());
        snapshot.encounterEpoch = reader.get<std::uint32_t>();
        snapshot.progressFlags = reader.get<std::uint16_t>();
        snapshot.host = getPose(reader);
        snapshot.guest = getPose(reader);
        snapshot.boss = getPose(reader);
        snapshot.bossHp = reader.real();
        snapshot.bossMaxHp = reader.real();
        if (!validSnapshot(snapshot))
            return std::nullopt;
        message.payload = snapshot;
        break;
    }
    case Message::Heartbeat:
    case Message::Leave:
        break;
    }
    return message;
}

} // namespace detail
} // namespace sotc::lan
