// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/StunClient.h"
#include "braincloud/internal/DirectPacket.h"
#include "braincloud/internal/SecureRandom.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <system_error>
#include <thread>
#include <utility>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if !defined(__EMSCRIPTEN__) && !(defined(TARGET_OS_WATCH) && TARGET_OS_WATCH)
#define BC_STUN_UDP
#ifdef _WIN32
// windows.h (via winsock2.h) otherwise defines min/max macros that break std::min.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")
#else
#include <arpa/inet.h>
#if !defined(__ANDROID__) || (defined(__ANDROID_API__) && __ANDROID_API__ >= 24)
#define BC_STUN_GETIFADDRS
#include <ifaddrs.h>
#include <net/if.h>
#endif
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#endif

namespace BrainCloud
{
namespace StunClient
{
namespace
{
    constexpr uint32_t COOKIE = 0x2112A442;
    constexpr size_t HEADER_SIZE = 20;
    constexpr size_t MAX_MESSAGE_SIZE = 1500;

    uint16_t read16(const uint8_t* bytes)
    {
        return static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
    }

    uint32_t read32(const uint8_t* bytes)
    {
        return (static_cast<uint32_t>(read16(bytes)) << 16) | read16(bytes + 2);
    }

    void write16(uint8_t* bytes, uint16_t value)
    {
        bytes[0] = static_cast<uint8_t>(value >> 8);
        bytes[1] = static_cast<uint8_t>(value);
    }

}

bool decodeBase64(const std::string& encoded, Bytes& decoded, size_t limit)
{
    static const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    Bytes output;
    uint32_t bits = 0;
    unsigned digits = 0;
    unsigned padding = 0;
    for (char c : encoded)
    {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=')
        {
            if (++padding > 2) return false;
            continue;
        }
        const auto digit = alphabet.find(c);
        if (padding || digit == std::string::npos) return false;
        bits = (bits << 6) | static_cast<uint32_t>(digit);
        ++digits;
        if (digits % 4 != 1)
            output.push_back(static_cast<uint8_t>(bits >> ((digits * 6) % 8)));
        if (output.size() > limit) return false;
    }
    if ((digits + padding) % 4 != 0 || digits % 4 == 1) return false;
    decoded.swap(output);
    return true;
}

namespace
{
#ifdef BC_STUN_UDP
#ifdef _WIN32
    using Socket = SOCKET;
    using AddressLength = int;
    constexpr Socket INVALID = INVALID_SOCKET;
#else
    using Socket = int;
    using AddressLength = socklen_t;
    constexpr Socket INVALID = -1;
#endif

    class ProbeSocket
    {
    public:
        ProbeSocket()
        {
#ifdef _WIN32
            WSADATA data;
            started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
            if (!started) return;
#endif
            handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        }

        ~ProbeSocket()
        {
#ifdef _WIN32
            if (handle != INVALID) closesocket(handle);
            if (started) WSACleanup();
#else
            if (handle != INVALID) close(handle);
#endif
        }

        ProbeSocket(const ProbeSocket&) = delete;
        ProbeSocket& operator=(const ProbeSocket&) = delete;

        Socket handle = INVALID;
#ifdef _WIN32
        bool started = false;
#endif
    };

    bool isReadable(Socket socket, int waitMs)
    {
#ifdef _WIN32
        fd_set read;
        FD_ZERO(&read);
        FD_SET(socket, &read);
        timeval timeout{waitMs / 1000, (waitMs % 1000) * 1000};
        return select(0, &read, nullptr, nullptr, &timeout) > 0;
#else
        pollfd read{socket, POLLIN, 0};
        return poll(&read, 1, waitMs) > 0 && (read.revents & POLLIN);
#endif
    }

    std::vector<sockaddr_in> resolve(const Configuration& configuration)
    {
        std::vector<sockaddr_in> servers;
        if (!configuration.port || configuration.host.empty()) return servers;

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* result = nullptr;
        if (getaddrinfo(configuration.host.c_str(), nullptr, &hints, &result) != 0)
            return servers;
        const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(result, freeaddrinfo);

        for (auto item = addresses.get(); item && servers.size() < 2; item = item->ai_next)
        {
            if (item->ai_addrlen < sizeof(sockaddr_in) || !item->ai_addr) continue;
            auto server = *reinterpret_cast<const sockaddr_in*>(item->ai_addr);
            server.sin_port = htons(configuration.port);
            if (servers.empty() || server.sin_addr.s_addr != servers.front().sin_addr.s_addr)
                servers.push_back(server);
        }
        return servers;
    }

    struct Pending
    {
        Transaction tx;
        size_t serverIndex;
    };

    std::vector<Address> measure(Socket socket, const Configuration& configuration,
                                 const std::vector<sockaddr_in>& servers, int firstTimeout,
                                 int attempts, const std::atomic<bool>& cancelled)
    {
        using Clock = std::chrono::steady_clock;
        std::vector<Address> results(servers.size());
        std::vector<Pending> pending;
        std::array<uint8_t, MAX_MESSAGE_SIZE + 1> buffer{};
        size_t answered = 0;

        // Use one socket for both servers. Otherwise port differences cannot classify the NAT.
        int timeout = firstTimeout;
        for (int attempt = 0; attempt < attempts && answered < servers.size() && !cancelled;
             ++attempt, timeout *= 2)
        {
            bool sent = false;
            for (size_t i = 0; i < servers.size(); ++i)
            {
                if (results[i].family || cancelled) continue;
                Pending request{{}, i};
                if (!secureRandomBytes(request.tx.data(), request.tx.size())) return results;

                const auto packet = buildRequest(request.tx, configuration.hasToken ? &configuration.token : nullptr);
                if (packet.empty()) continue;
                const auto count = sendto(socket, reinterpret_cast<const char*>(packet.data()),
                    static_cast<int>(packet.size()), 0, reinterpret_cast<const sockaddr*>(&servers[i]),
                    sizeof(servers[i]));
                if (count > 0 && static_cast<size_t>(count) == packet.size())
                {
                    pending.push_back(request);
                    sent = true;
                }
            }
            if (!sent) continue;

            const auto deadline = Clock::now() + std::chrono::milliseconds(timeout);
            while (answered < servers.size() && !cancelled)
            {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
                if (remaining <= 0) break;
                if (!isReadable(socket, static_cast<int>(std::min<int64_t>(remaining, 100)))) continue;

                sockaddr_in from{};
                AddressLength fromSize = sizeof(from);
                const auto size = recvfrom(socket, reinterpret_cast<char*>(buffer.data()),
                    static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);
                if (size < static_cast<int>(HEADER_SIZE) || from.sin_family != AF_INET) continue;

                for (const auto& request : pending)
                {
                    const auto& server = servers[request.serverIndex];
                    auto& mapped = results[request.serverIndex];
                    if (!mapped.family && from.sin_addr.s_addr == server.sin_addr.s_addr &&
                        from.sin_port == server.sin_port && parseResponse(buffer.data(), size, request.tx, mapped))
                    {
                        ++answered;
                        break;
                    }
                }
            }
        }
        return results;
    }
#endif
}

struct UdpSocket::Impl
{
#ifdef BC_STUN_UDP
    ProbeSocket socket;
    uint16_t boundPort = 0;
#endif
};

#ifdef BC_STUN_UDP
namespace
{
    Address fromNative(const sockaddr_in& native)
    {
        Address result;
        result.family = 1;
        result.port = ntohs(native.sin_port);
        std::memcpy(result.bytes.data(), &native.sin_addr, 4);
        return result;
    }

    sockaddr_in toNative(const Address& address)
    {
        sockaddr_in native{};
        native.sin_family = AF_INET;
        native.sin_port = htons(address.port);
        std::memcpy(&native.sin_addr, address.bytes.data(), 4);
        return native;
    }

    void appendLocal(std::vector<Address>& found, const sockaddr_in& native, uint16_t port)
    {
        auto address = fromNative(native);
        const auto& ip = address.bytes;
        if (ip[0] == 0 || ip[0] == 127 || (ip[0] == 169 && ip[1] == 254)) return;
        address.port = port;
        if (std::find(found.begin(), found.end(), address) == found.end())
            found.push_back(address);
    }

    void gatherLocal(std::vector<Address>& found, const std::vector<sockaddr_in>& servers, uint16_t port)
    {
#if defined(BC_STUN_GETIFADDRS)
        ifaddrs* interfaces = nullptr;
        if (getifaddrs(&interfaces) == 0)
        {
            const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(interfaces, freeifaddrs);
            for (auto item = owner.get(); item && found.size() < 16; item = item->ifa_next)
            {
                if (item->ifa_addr && item->ifa_addr->sa_family == AF_INET && (item->ifa_flags & IFF_UP))
                    appendLocal(found, *reinterpret_cast<const sockaddr_in*>(item->ifa_addr), port);
            }
        }
#elif defined(_WIN32)
        // Resolving the local hostname supplies IPv4 interface addresses on Windows.
        char host[256]{};
        if (gethostname(host, sizeof(host) - 1) == 0)
        {
            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            addrinfo* addresses = nullptr;
            if (getaddrinfo(host, nullptr, &hints, &addresses) == 0)
            {
                const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owner(addresses, freeaddrinfo);
                for (auto item = owner.get(); item && found.size() < 16; item = item->ai_next)
                {
                    if (item->ai_addr && item->ai_addrlen >= sizeof(sockaddr_in))
                        appendLocal(found, *reinterpret_cast<const sockaddr_in*>(item->ai_addr), port);
                }
            }
        }
#endif
        if (!found.empty() || servers.empty()) return;

        // Connecting this temporary socket only selects a local interface. It sends no datagram.
        const ProbeSocket route;
        sockaddr_in local{};
        AddressLength length = sizeof(local);
        if (route.handle != INVALID &&
            connect(route.handle, reinterpret_cast<const sockaddr*>(&servers.front()),
                    sizeof(sockaddr_in)) == 0 &&
            getsockname(route.handle, reinterpret_cast<sockaddr*>(&local), &length) == 0)
        {
            appendLocal(found, local, port);
        }
    }
}
#endif

UdpSocket::UdpSocket() : m_impl(new Impl())
{
#ifdef BC_STUN_UDP
    auto socket = m_impl->socket.handle;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    AddressLength length = sizeof(local);
    if (socket != INVALID &&
        bind(socket, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0 &&
        getsockname(socket, reinterpret_cast<sockaddr*>(&local), &length) == 0)
    {
        m_impl->boundPort = ntohs(local.sin_port);
    }
#endif
}

UdpSocket::~UdpSocket() = default;

bool UdpSocket::isValid() const { return port() != 0; }

uint16_t UdpSocket::port() const
{
#ifdef BC_STUN_UDP
    return m_impl->boundPort;
#else
    return 0;
#endif
}

bool UdpSocket::send(const uint8_t* bytes, size_t size, const Address& destination) const
{
#ifdef BC_STUN_UDP
    if (!isValid() || destination.family != 1 || size > MAX_MESSAGE_SIZE) return false;
    const auto native = toNative(destination);
    return sendto(m_impl->socket.handle, reinterpret_cast<const char*>(bytes),
                  static_cast<int>(size), 0, reinterpret_cast<const sockaddr*>(&native),
                  sizeof(native)) == static_cast<int>(size);
#else
    (void)bytes; (void)size; (void)destination;
    return false;
#endif
}

size_t UdpSocket::receive(uint8_t* bytes, size_t capacity, Address& from) const
{
#ifdef BC_STUN_UDP
    if (!isValid() || !isReadable(m_impl->socket.handle, 0)) return 0;
    sockaddr_in native{};
    AddressLength length = sizeof(native);
    const auto size = recvfrom(m_impl->socket.handle, reinterpret_cast<char*>(bytes),
        static_cast<int>(std::min(capacity, MAX_MESSAGE_SIZE)), 0,
        reinterpret_cast<sockaddr*>(&native), &length);
    if (size <= 0 || native.sin_family != AF_INET) return 0;
    from = fromNative(native);
    return static_cast<size_t>(size);
#else
    (void)bytes; (void)capacity; (void)from;
    return 0;
#endif
}

Candidates UdpSocket::gather(const Configuration& configuration, bool includeLocal,
                             const std::atomic<bool>& cancelled) const
{
    Candidates candidates;
#ifdef BC_STUN_UDP
    if (!isValid() || cancelled) return candidates;
    auto servers = resolve(configuration);
    if (servers.size() > 1) servers.resize(1);
    const auto mapped = measure(m_impl->socket.handle, configuration, servers, 300, 2, cancelled);
    if (!mapped.empty()) candidates.mapped = mapped.front();
    if (includeLocal && !cancelled) gatherLocal(candidates.local, servers, port());
#else
    (void)configuration; (void)includeLocal; (void)cancelled;
#endif
    return candidates;
}

Address parseIPv4(const std::string& ip, uint16_t port)
{
#ifdef BC_STUN_UDP
    sockaddr_in native{};
    native.sin_port = htons(port);
    if (port && inet_pton(AF_INET, ip.c_str(), &native.sin_addr) == 1)
        return fromNative(native);
#else
    (void)ip; (void)port;
#endif
    return {};
}

std::string formatIPv4(const Address& address)
{
    const auto& ip = address.bytes;
    return std::to_string(ip[0]) + "." + std::to_string(ip[1]) + "." +
           std::to_string(ip[2]) + "." + std::to_string(ip[3]);
}

bool supportsUdp()
{
#ifdef BC_STUN_UDP
    return true;
#else
    return false;
#endif
}

Configuration readConfiguration(const Json::Value& stun)
{
    Configuration result;
    if (!stun.isObject()) return result;
    const auto& host = stun["host"];
    const auto& port = stun["port"];
    if (host.isString() && port.isInt() && port.asInt() > 0 && port.asInt() <= 65535)
    {
        result.host = host.asString();
        result.port = static_cast<uint16_t>(port.asInt());
        const auto& token = stun["token"];
        if (token.isString()) result.hasToken = decodeBase64(token.asString(), result.token, MAX_MESSAGE_SIZE - HEADER_SIZE - 4);
    }
    return result;
}

Bytes buildRequest(const Transaction& transaction, const Bytes* token)
{
    if (token && token->size() > MAX_MESSAGE_SIZE - HEADER_SIZE - 4) return {};
    const size_t body = token ? (4 + ((token->size() + 3) & ~size_t(3))) : 0;
    Bytes message(HEADER_SIZE + body);
    write16(message.data(), 0x0001);
    write16(message.data() + 2, static_cast<uint16_t>(body));
    write16(message.data() + 4, COOKIE >> 16);
    write16(message.data() + 6, COOKIE & 0xffff);
    std::copy(transaction.begin(), transaction.end(), message.begin() + 8);
    if (token)
    {
        write16(message.data() + 20, 0xBC01);
        write16(message.data() + 22, static_cast<uint16_t>(token->size()));
        std::copy(token->begin(), token->end(), message.begin() + 24);
    }
    return message;
}

uint32_t fingerprint(const uint8_t* bytes, size_t size)
{
    uint32_t crc = 0xffffffff;
    for (size_t i = 0; i < size; ++i)
    {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320 : 0);
    }
    return ~crc ^ 0x5354554e;
}

bool parseResponse(const uint8_t* datagram, size_t size, const Transaction& tx, Address& mapped)
{
    if (!datagram || size < HEADER_SIZE || size > MAX_MESSAGE_SIZE || size % 4 ||
        read16(datagram) != 0x0101 || read16(datagram + 2) != size - HEADER_SIZE ||
        read32(datagram + 4) != COOKIE || !std::equal(tx.begin(), tx.end(), datagram + 8))
        return false;

    Address address;
    for (size_t pos = HEADER_SIZE; pos < size;)
    {
        const auto type = read16(datagram + pos);
        const size_t length = read16(datagram + pos + 2);
        const size_t start = pos + 4;
        const size_t end = start + ((length + 3) & ~size_t(3));
        if (end > size) return false;

        const auto* value = datagram + start;
        if (type == 0x0020)
        {
            if (length < 4) return false;
            const uint8_t family = value[1];
            const size_t ipSize = family == 1 ? 4 : family == 2 ? 16 : 0;
            if (ipSize == 0 || length != ipSize + 4 || address.family) return false;
            address.family = family;
            address.port = read16(value + 2) ^ (COOKIE >> 16);
            for (size_t i = 0; i < ipSize; ++i)
                address.bytes[i] = value[4 + i] ^ datagram[4 + i];
        }
        else if (type == 0x8028)
        {
            if (length != 4 || end != size || read32(value) != fingerprint(datagram, pos))
                return false;
        }
        pos = end;
    }
    if (!address.family) return false;
    mapped = address;
    return true;
}

bool Address::operator==(const Address& other) const
{
    return family == other.family && port == other.port && bytes == other.bytes;
}

Report summarize(const std::vector<Address>& mapped)
{
    Report report;
    const Address* first = nullptr;
    for (const auto& endpoint : mapped)
    {
        if (!endpoint.family) continue;
        if (!first)
        {
            first = &endpoint;
            report.udp = true;
        }
        else if (!(endpoint == *first))
        {
            report.mapping = "apdm";
            return report;
        }
        else
        {
            report.mapping = "eim";
        }
    }
    return report;
}

Json::Value Report::toNatInfo() const
{
    Json::Value info(Json::objectValue);
    info["v"] = 1;
    info["mapping"] = mapping;
    info["udp"] = udp;
    Json::Value crypto(Json::arrayValue);
    if (DirectPacket::isSupported(DirectPacket::Cipher::ChaCha20Poly1305))
        crypto.append("chacha20-poly1305");
    crypto.append("hmac-sha256");
    info["crypto"] = std::move(crypto);
    return info;
}

std::shared_ptr<Probe> Probe::start(const Configuration& configuration)
{
    auto probe = std::make_shared<Probe>();
#ifdef BC_STUN_UDP
    // The worker owns its inputs and result, never the RTT client. DNS may finish after disconnect.
    try
    {
        std::thread([configuration, probe] {
            try
            {
                const ProbeSocket socket;
                if (!probe->cancelled && socket.handle != INVALID)
                    probe->report = summarize(measure(socket.handle, configuration, resolve(configuration),
                                                      400, 3, probe->cancelled));
            }
            catch (const std::exception&)
            {
                // A failed probe is an unknown mapping with no UDP response.
            }
            probe->finished = true;
        }).detach();
        return probe;
    }
    catch (const std::system_error&)
    {
        // A failed worker launch behaves like an unreachable probe.
    }
#else
    (void)configuration;
#endif
    probe->finished = true;
    return probe;
}
}
}
