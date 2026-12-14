// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"
#include "braincloud/internal/DirectPacket.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace
{
namespace Packet = BrainCloud::DirectPacket;
const Packet::PairKey pairKey{{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
const Packet::Header punchHeader{0, 1, {{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17}}, 5};
const Packet::Bytes punch{16, 0, 0, 0, 1};

template<class Bytes>
std::string hex(const Bytes& bytes)
{
    const char digits[] = "0123456789abcdef";
    std::string result;
    for (auto byte : bytes)
    {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

void checkPacket(Packet::Cipher cipher, const char* expectedKey, const char* expectedDatagram,
                 const char* expectedFullTag)
{
    const auto key = Packet::deriveKey(pairKey, cipher, punchHeader);
    EXPECT_EQ(expectedKey, hex(key));
    EXPECT_EQ(key, Packet::deriveKeyFromExtracted(Packet::extractKey(pairKey), cipher, punchHeader));
    const auto datagram = Packet::seal(cipher, key, punchHeader, punch.data(), punch.size());
    EXPECT_EQ(expectedDatagram, hex(datagram));

    Packet::Bytes payload;
    ASSERT_TRUE(Packet::open(cipher, key, 0, 1, datagram.data(), datagram.size(), payload));
    EXPECT_EQ(punch, payload);
    EXPECT_FALSE(Packet::open(cipher, key, 1, 0, datagram.data(), datagram.size(), payload));

    for (size_t i = 0; i < datagram.size(); ++i)
    {
        auto changed = datagram;
        changed[i] ^= 1;
        EXPECT_FALSE(Packet::open(cipher, key, 0, 1, changed.data(), changed.size(), payload)) << i;
        EXPECT_EQ(punch, payload);
    }

    Packet::Bytes full{2, 0xd1, 0x23, 0x40, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < 1024; ++i) full.push_back(static_cast<uint8_t>(i));
    auto header = punchHeader;
    header.sequence = 0x0102030405060708ULL;
    const auto fullDatagram = Packet::seal(cipher, key, header, full.data(), full.size());
    EXPECT_EQ(1068u, fullDatagram.size());
    EXPECT_EQ(expectedFullTag, hex(Packet::Bytes(fullDatagram.end() - Packet::TAG_LENGTH, fullDatagram.end())));
    Packet::Header decoded{};
    ASSERT_TRUE(Packet::tryReadHeader(fullDatagram.data(), fullDatagram.size(), decoded));
    EXPECT_EQ(header.sequence, decoded.sequence);
    EXPECT_EQ(header.epoch, decoded.epoch);
    ASSERT_TRUE(Packet::open(cipher, key, 0, 1, fullDatagram.data(), fullDatagram.size(), payload));
    EXPECT_EQ(full, payload);

    header = punchHeader;
    ++header.sequence;
    const auto empty = Packet::seal(cipher, key, header, nullptr, 0);
    EXPECT_EQ(Packet::OVERHEAD, empty.size());
    ASSERT_TRUE(Packet::open(cipher, key, 0, 1, empty.data(), empty.size(), payload));
    EXPECT_TRUE(payload.empty());
}

TEST(DirectPacket, HmacMatchesCSharpVectors)
{
    checkPacket(Packet::Cipher::HmacSha256,
        "0c3cf0a6686f46f4848d36128969a1bc1ca024809751e8ba972b2d4f42552732",
        "b100011011121314151617000000000000000510000000018b81b3f2d111c7a9e48463375ac28c13",
        "e6be093c0d74a1aa68484a5b009c2279");
}

TEST(DirectPacket, EncryptionMatchesCSharpVectorsWhenAvailable)
{
    const auto cipher = Packet::Cipher::ChaCha20Poly1305;
    if (!Packet::isSupported(cipher))
    {
        EXPECT_THROW(Packet::deriveKey(pairKey, cipher, punchHeader), std::invalid_argument);
        return;
    }

    checkPacket(cipher,
        "2204a6dd79af04b43d319cab844520fd9406438526448b81e075b7198e9e45c1",
        "b100011011121314151617000000000000000519918d80a24f673f459f5f353173c9685a6e6e2e40",
        "af8efa21e96fc8e5d60c9bf5d1974461");
    auto header = punchHeader;
    std::swap(header.sender, header.receiver);
    EXPECT_EQ("4ffdc8cbd25c2fd112b06daae019d3871bab182bbd2d35562ed4304483feb29f",
              hex(Packet::deriveKey(pairKey, cipher, header)));
    header.sender = 3;
    header.receiver = 7;
    EXPECT_EQ("2ccba3754420ea1da0c41b9b6bf6525dc83c3852878cfc6f0f8e9ff8ff791773",
              hex(Packet::deriveKey(pairKey, cipher, header)));
    header = punchHeader;
    for (auto& byte : header.epoch) byte += 0x10;
    EXPECT_EQ("c13baac947ab539a2a24c90ab1522c86f9112d6e40e35310d193df201d7fff75",
              hex(Packet::deriveKey(pairKey, cipher, header)));
}

TEST(DirectPacket, EnforcesDatagramBounds)
{
    const auto cipher = Packet::Cipher::HmacSha256;
    const auto key = Packet::deriveKey(pairKey, cipher, punchHeader);
    Packet::Bytes data(Packet::MAX_DATAGRAM_LENGTH - Packet::OVERHEAD + 1, 0x42);
    EXPECT_THROW(Packet::seal(cipher, key, punchHeader, data.data(), data.size()), std::invalid_argument);
    auto datagram = Packet::seal(cipher, key, punchHeader, data.data(), data.size() - 1);
    EXPECT_EQ(Packet::MAX_DATAGRAM_LENGTH, datagram.size());

    Packet::Bytes payload;
    ASSERT_TRUE(Packet::open(cipher, key, 0, 1, datagram.data(), datagram.size(), payload));
    data.pop_back();
    EXPECT_EQ(data, payload);
    Packet::Header header{};
    EXPECT_FALSE(Packet::tryReadHeader(datagram.data(), Packet::OVERHEAD - 1, header));
    datagram.push_back(0);
    EXPECT_FALSE(Packet::tryReadHeader(datagram.data(), datagram.size(), header));
}
}
