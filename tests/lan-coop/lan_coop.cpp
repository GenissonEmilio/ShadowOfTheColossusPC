#include "lan_protocol.h"

#include <exception>
#include <limits>
#include <random>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace sotc::lan {
namespace {

using namespace std::chrono_literals;
using detail::Message;
using detail::MessageData;
using detail::ProtocolVersion;
using TimePoint = Session::Clock::time_point;

constexpr auto PollInterval = 33ms;
constexpr auto HandshakeInterval = 250ms;
constexpr auto ChallengeTimeout = 1500ms;
constexpr auto ConnectTimeout = 5s;
constexpr auto PeerTimeout = 3s;
constexpr auto StateLifetime = 200ms;
constexpr int ReceiveBudget = 16;

#ifdef _WIN32
using SocketHandle = SOCKET;
using AddressLength = int;
constexpr auto InvalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
using AddressLength = socklen_t;
constexpr auto InvalidSocket = -1;
#endif

using Address = sockaddr_in;

bool sameAddress(const Address& lhs, const Address& rhs)
{
    return lhs.sin_family == rhs.sin_family && lhs.sin_addr.s_addr == rhs.sin_addr.s_addr &&
           lhs.sin_port == rhs.sin_port;
}

bool isUnicast(const Address& address)
{
    const auto firstOctet = ntohl(address.sin_addr.s_addr) >> 24;
    return address.sin_family == AF_INET && firstOctet > 0 && firstOctet < 224;
}

std::optional<Address> parseAddress(const Config& config)
{
    Address address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(config.port);
    if (config.address.find('\0') != std::string::npos ||
        inet_pton(AF_INET, config.address.c_str(), &address.sin_addr) != 1 || !isUnicast(address))
        return std::nullopt;
    return address;
}

std::optional<std::uint64_t> randomToken()
{
    try {
        std::random_device entropy;
        return std::uniform_int_distribution<std::uint64_t>{
            1, std::numeric_limits<std::uint64_t>::max()}(entropy);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

class UdpSocket {
public:
    ~UdpSocket() { close(); }
    UdpSocket() = default;
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    Error open(Role role, const Address& address)
    {
#ifdef _WIN32
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            return Error::Socket;
        winsock_ = true;
        handle_ = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
#else
        handle_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#endif
        if (handle_ == InvalidSocket || !makeNonblocking())
            return Error::Socket;

        if (role == Role::Host) {
#ifdef _WIN32
            const int exclusive = 1;
            if (setsockopt(handle_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                           reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0)
                return Error::Socket;
#endif
            if (bind(handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
                return Error::Bind;
        } else {
            if (connect(handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
                return Error::Socket;
            destination_ = address;
        }

        Address local{};
        AddressLength length = sizeof(local);
        if (getsockname(handle_, reinterpret_cast<sockaddr*>(&local), &length) != 0)
            return Error::Socket;
        port_ = ntohs(local.sin_port);
        return Error::None;
    }

    void close()
    {
        if (handle_ != InvalidSocket) {
#ifdef _WIN32
            closesocket(handle_);
#else
            ::close(handle_);
#endif
            handle_ = InvalidSocket;
        }
#ifdef _WIN32
        if (winsock_) {
            WSACleanup();
            winsock_ = false;
        }
#endif
        destination_.reset();
        port_ = 0;
    }

    bool isOpen() const { return handle_ != InvalidSocket; }
    std::uint16_t port() const { return port_; }

    void transmit(const detail::Datagram& packet, const Address& recipient)
    {
        const auto* bytes = reinterpret_cast<const char*>(packet.bytes.data());
        const auto size = static_cast<int>(packet.size);
        if (destination_) {
            send(handle_, bytes, size, 0);
        } else {
            sendto(handle_, bytes, size, 0,
                   reinterpret_cast<const sockaddr*>(&recipient), sizeof(recipient));
        }
    }

    enum class Receive { Empty, Discarded, Ready };

    Receive receive(MessageData& message, Address& sender)
    {
        std::array<std::uint8_t, detail::MaxDatagram + 1> packet;
        auto* bytes = reinterpret_cast<char*>(packet.data());
        const auto size = static_cast<int>(packet.size());
        AddressLength length = sizeof(sender);
        const auto count = destination_ ? recv(handle_, bytes, size, 0)
            : recvfrom(handle_, bytes, size, 0, reinterpret_cast<sockaddr*>(&sender), &length);
        if (count < 0) {
#ifdef _WIN32
            const int error = WSAGetLastError();
            if (error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAEINTR)
                return Receive::Discarded;
#endif
            return Receive::Empty;
        }
        if (destination_)
            sender = *destination_;
        if (!isUnicast(sender) || !sender.sin_port)
            return Receive::Discarded;
        auto decoded = detail::decode(packet.data(), static_cast<std::size_t>(count));
        if (!decoded)
            return Receive::Discarded;
        message = *decoded;
        return Receive::Ready;
    }

private:
    bool makeNonblocking()
    {
#ifdef _WIN32
        u_long enabled = 1;
        return ioctlsocket(handle_, FIONBIO, &enabled) == 0;
#else
        const int flags = fcntl(handle_, F_GETFL);
        return flags >= 0 && fcntl(handle_, F_SETFL, flags | O_NONBLOCK) == 0 &&
               fcntl(handle_, F_SETFD, FD_CLOEXEC) == 0;
#endif
    }

    SocketHandle handle_ = InvalidSocket;
    std::optional<Address> destination_;
    std::uint16_t port_ = 0;
#ifdef _WIN32
    bool winsock_ = false;
#endif
};

struct Peer {
    Address address;
    std::uint64_t guestToken;
    std::uint64_t hostToken;

    bool matches(const Address& sender, const detail::Header& header) const
    {
        return sameAddress(address, sender) &&
               guestToken == header.guestToken && hostToken == header.hostToken;
    }
};

} // namespace

struct Session::Impl {
    UdpSocket socket;
    Role role = Role::Off;
    Status status = Status::Off;
    Error error = Error::None;
    DiscIdentity disc{};

    Address hostAddress{};
    std::uint64_t guestToken = 0;
    std::optional<Peer> pending;
    std::optional<Peer> active;
    std::optional<TimePoint> connectingSince;
    TimePoint challengeExpires{};
    TimePoint nextHandshake{};
    TimePoint nextPoll{};
    TimePoint lastContact{};
    TimePoint lastState{};
    std::uint32_t receivedSequence = 0;
    std::uint32_t sentSequence = 0;
    bool handshakeSent = false;

    Input localInput;
    std::optional<Snapshot> localSnapshot;
    std::optional<Input> remoteInput;
    std::optional<Snapshot> remoteSnapshot;

    bool fail(Error reason)
    {
        error = reason;
        disconnect(Status::Error);
        socket.close();
        return false;
    }

    void disconnect(Status reason)
    {
        active.reset();
        pending.reset();
        remoteInput.reset();
        remoteSnapshot.reset();
        receivedSequence = 0;
        sentSequence = 0;
        status = reason;
        if (role == Role::Guest)
            socket.close();
    }

    void transmit(const Peer& peer, Message kind, std::uint32_t sequence, const detail::Payload& payload)
    {
        const auto packet = detail::encode({
            {kind, ProtocolVersion, peer.guestToken, peer.hostToken, sequence}, payload,
        });
        if (packet)
            socket.transmit(*packet, peer.address);
    }

    void handshake(const Peer& peer, Message kind)
    {
        if (!handshakeSent) {
            transmit(peer, kind, 0, disc);
            handshakeSent = true;
        }
    }

    void sendState(Message kind, const detail::Payload& payload = {})
    {
        if (active)
            transmit(*active, kind, ++sentSequence, payload);
    }

    void promote(Peer peer, TimePoint now)
    {
        active = peer;
        pending.reset();
        status = Status::Connected;
        lastContact = now;
    }

    void receiveHello(const MessageData& message, const Address& sender, TimePoint now)
    {
        if (active || handshakeSent)
            return;
        const auto token = message.header.guestToken;
        if (message.header.version != ProtocolVersion || std::get<DiscIdentity>(message.payload) != disc) {
            handshake({sender, token, 0}, Message::Reject);
            return;
        }
        if (pending) {
            if (!sameAddress(pending->address, sender) || pending->guestToken != token)
                return;
        } else {
            const auto hostToken = randomToken();
            if (!hostToken) {
                fail(Error::Random);
                return;
            }
            pending = Peer{sender, token, *hostToken};
            challengeExpires = now + ChallengeTimeout;
        }
        handshake(*pending, Message::Challenge);
    }

    void receiveConfirm(const MessageData& message, const Address& sender, TimePoint now)
    {
        if (std::get<DiscIdentity>(message.payload) != disc)
            return;
        if (!active && pending && pending->matches(sender, message.header))
            promote(*pending, now);
        if (active && active->matches(sender, message.header))
            handshake(*active, Message::Accept);
    }

    void receiveGuestHandshake(const MessageData& message, const Address& sender, TimePoint now)
    {
        const auto& header = message.header;
        if (header.guestToken != guestToken)
            return;
        if (header.kind == Message::Reject) {
            disconnect(Status::Incompatible);
            return;
        }
        if (header.kind != Message::Challenge && header.kind != Message::Accept)
            return;
        if (header.version != ProtocolVersion || std::get<DiscIdentity>(message.payload) != disc) {
            disconnect(Status::Incompatible);
            return;
        }
        if (header.kind == Message::Challenge) {
            if (!pending || !pending->matches(sender, header)) {
                pending = Peer{sender, guestToken, header.hostToken};
                challengeExpires = now + ChallengeTimeout;
                nextHandshake = now;
            }
        } else if (pending && pending->matches(sender, header)) {
            promote(*pending, now);
        }
    }

    void receive(const MessageData& message, const Address& sender, TimePoint now)
    {
        const auto& header = message.header;
        if (role == Role::Host && header.kind == Message::Hello) {
            receiveHello(message, sender, now);
            return;
        }
        if (role == Role::Guest && status == Status::Connecting) {
            receiveGuestHandshake(message, sender, now);
            return;
        }
        if (header.version != ProtocolVersion)
            return;
        if (role == Role::Host && header.kind == Message::Confirm) {
            receiveConfirm(message, sender, now);
            return;
        }
        if (!active || !active->matches(sender, header) ||
            !detail::sequenceNewer(header.sequence, receivedSequence))
            return;

        switch (header.kind) {
        case Message::Leave:
            disconnect(Status::PeerLeft);
            return;
        case Message::Controls:
            if (role != Role::Host)
                return;
            remoteInput = std::get<Input>(message.payload);
            break;
        case Message::State:
            if (role != Role::Guest)
                return;
            remoteSnapshot = std::get<Snapshot>(message.payload);
            break;
        case Message::Heartbeat:
            if (role != Role::Guest)
                return;
            remoteSnapshot.reset();
            break;
        default:
            return;
        }
        receivedSequence = header.sequence;
        lastState = lastContact = now;
    }

    void update(TimePoint now)
    {
        if (active && now - lastContact >= PeerTimeout)
            disconnect(Status::PeerTimedOut);
        if ((remoteInput || remoteSnapshot) && now - lastState >= StateLifetime) {
            remoteInput.reset();
            remoteSnapshot.reset();
        }
        if (!socket.isOpen() || now < nextPoll)
            return;
        nextPoll = now + PollInterval;

        if (status == Status::Connecting) {
            if (!connectingSince)
                connectingSince = now;
            if (now - *connectingSince >= ConnectTimeout) {
                disconnect(Status::PeerTimedOut);
                return;
            }
        }
        if (pending && now >= challengeExpires)
            pending.reset();

        handshakeSent = false;
        for (int i = 0; i < ReceiveBudget && socket.isOpen(); ++i) {
            Address sender{};
            MessageData message;
            const auto result = socket.receive(message, sender);
            if (result == UdpSocket::Receive::Empty)
                break;
            if (result == UdpSocket::Receive::Ready)
                receive(message, sender, now);
        }

        if (status == Status::Connecting && now >= nextHandshake) {
            if (pending)
                handshake(*pending, Message::Confirm);
            else
                handshake({hostAddress, guestToken, 0}, Message::Hello);
            nextHandshake = now + HandshakeInterval;
        }

        if (status == Status::Connected) {
            if (role == Role::Guest)
                sendState(Message::Controls, localInput);
            else if (localSnapshot)
                sendState(Message::State, *localSnapshot);
            else
                sendState(Message::Heartbeat);
        }
    }
};

Session::Session() = default;
Session::~Session() { stop(); }

bool Session::start(const Config& config)
{
    stop();
    if (config.role == Role::Off)
        return true;
    impl_ = std::make_unique<Impl>();
    auto& session = *impl_;
    session.role = config.role;
    if ((config.role != Role::Host && config.role != Role::Guest) ||
        (config.role == Role::Guest && !config.port))
        return session.fail(Error::InvalidConfig);
    if (!detail::validDisc(config.disc))
        return session.fail(Error::InvalidDisc);
    const auto address = parseAddress(config);
    if (!address)
        return session.fail(Error::InvalidAddress);

    session.disc = config.disc;
    if (config.role == Role::Guest) {
        const auto token = randomToken();
        if (!token)
            return session.fail(Error::Random);
        session.guestToken = *token;
        session.hostAddress = *address;
    }
    if (const auto error = session.socket.open(config.role, *address); error != Error::None)
        return session.fail(error);
    session.status = config.role == Role::Host ? Status::Waiting : Status::Connecting;
    return true;
}

void Session::stop()
{
    if (impl_) {
        impl_->sendState(Message::Leave);
        impl_.reset();
    }
}

void Session::update(Clock::time_point now)
{
    if (impl_)
        impl_->update(now);
}

Status Session::status() const { return impl_ ? impl_->status : Status::Off; }
Error Session::error() const { return impl_ ? impl_->error : Error::None; }
std::uint16_t Session::localPort() const { return impl_ ? impl_->socket.port() : 0; }

bool Session::setInput(const Input& input)
{
    if (!impl_ || impl_->role != Role::Guest)
        return false;
    const bool valid = detail::validInput(input);
    impl_->localInput = valid ? input : Input{};
    return valid;
}

bool Session::setSnapshot(const Snapshot& snapshot)
{
    if (!impl_ || impl_->role != Role::Host)
        return false;
    const bool valid = detail::validSnapshot(snapshot);
    if (valid)
        impl_->localSnapshot = snapshot;
    else
        impl_->localSnapshot.reset();
    return valid;
}

void Session::clearSnapshot()
{
    if (impl_)
        impl_->localSnapshot.reset();
}

const Input* Session::remoteInput() const
{
    return impl_ && impl_->remoteInput ? &*impl_->remoteInput : nullptr;
}

const Snapshot* Session::remoteSnapshot() const
{
    return impl_ && impl_->remoteSnapshot ? &*impl_->remoteSnapshot : nullptr;
}

} // namespace sotc::lan
