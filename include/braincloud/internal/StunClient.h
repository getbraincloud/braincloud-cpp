// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include "json/json.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace BrainCloud
{
namespace StunClient
{
    using Bytes = std::vector<uint8_t>;
    using Transaction = std::array<uint8_t, 12>;

    struct Address
    {
        std::array<uint8_t, 16> bytes{};
        uint8_t family = 0;
        uint16_t port = 0;

        bool operator==(const Address& other) const;
    };

    struct Configuration
    {
        std::string host;
        uint16_t port = 0;
        Bytes token;
        bool hasToken = false;
    };

    struct Candidates
    {
        Address mapped;
        std::vector<Address> local;
    };

    // A bound IPv4 UDP socket. Gathering and the handshake use the same source port.
    class UdpSocket
    {
    public:
        UdpSocket();
        ~UdpSocket();

        bool isValid() const;
        uint16_t port() const;
        bool send(const uint8_t* bytes, size_t size, const Address& destination) const;
        size_t receive(uint8_t* bytes, size_t capacity, Address& from) const;
        Candidates gather(const Configuration& configuration, bool includeLocal,
                                    const std::atomic<bool>& cancelled) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

    Address parseIPv4(const std::string& ip, uint16_t port);
    std::string formatIPv4(const Address& address);
    bool decodeBase64(const std::string& text, Bytes& decoded, size_t limit);

    struct Report
    {
        const char* mapping = "unknown";
        bool udp = false;

        // Only capabilities are serialized. The mapped endpoint stays on this device.
        Json::Value toNatInfo() const;
    };

    struct Probe
    {
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        Report report;

        static std::shared_ptr<Probe> start(const Configuration& configuration);
    };

    bool supportsUdp();
    Configuration readConfiguration(const Json::Value& stun);
    Bytes buildRequest(const Transaction& transaction, const Bytes* token);
    bool parseResponse(const uint8_t* datagram, size_t size, const Transaction& transaction, Address& mapped);
    uint32_t fingerprint(const uint8_t* bytes, size_t size);
    Report summarize(const std::vector<Address>& mapped);
}
}
