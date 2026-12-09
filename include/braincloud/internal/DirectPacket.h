// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#ifndef BRAINCLOUD_DIRECT_PACKET_H
#define BRAINCLOUD_DIRECT_PACKET_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BrainCloud
{
namespace DirectPacket
{
    // Wire layout: format, sender, receiver, 8-byte epoch, big-endian 64-bit sequence,
    // payload, then a 16-byte authentication tag. The complete header is authenticated.
    constexpr uint8_t FORMAT = 0xB1;
    constexpr size_t HEADER_LENGTH = 19;
    constexpr size_t TAG_LENGTH = 16;
    constexpr size_t OVERHEAD = HEADER_LENGTH + TAG_LENGTH;
    constexpr size_t MAX_DATAGRAM_LENGTH = 1232;

    using PairKey = std::array<uint8_t, 16>;
    using Key = std::array<uint8_t, 32>;
    using Epoch = std::array<uint8_t, 8>;
    using Bytes = std::vector<uint8_t>;

    enum class Cipher
    {
        HmacSha256,
        ChaCha20Poly1305
    };

    struct Header
    {
        uint8_t sender;
        uint8_t receiver;
        Epoch epoch;
        uint64_t sequence;
    };

    bool isSupported(Cipher cipher);
    Key extractKey(const PairKey& pairKey);
    Key deriveKeyFromExtracted(const Key& extracted, Cipher cipher, const Header& header);
    Key deriveKey(const PairKey& pairKey, Cipher cipher, const Header& header);

    // The caller assigns a unique sequence per epoch and direction and enforces replay protection.
    Bytes seal(Cipher cipher, const Key& key, const Header& header,
               const uint8_t* payload, size_t size);
    // Parses only the wire format. Header fields are untrusted until open succeeds.
    bool tryReadHeader(const uint8_t* datagram, size_t size, Header& header);

    // The caller owns the receive buffer until this returns. On failure, payload is unchanged.
    bool open(Cipher cipher, const Key& key, uint8_t expectedSender, uint8_t expectedReceiver,
              const uint8_t* datagram, size_t size, Bytes& payload);
}
}

#endif
