// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"

#include "braincloud/BrainCloudClient.h"
#include "braincloud/BrainCloudRelay.h"
#include "braincloud/internal/DirectPacket.h"
#include "braincloud/internal/StunClient.h"

namespace
{
namespace Stun = BrainCloud::StunClient;
const Stun::Transaction transaction{{0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae}};

TEST(StunClient, BuildsBindingRequestWithPaddedTokenFirst)
{
    const Stun::Bytes token{1, 2, 3, 4, 5};
    const Stun::Bytes expected{
        0, 1, 0, 12, 0x21, 0x12, 0xa4, 0x42,
        0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
        0xbc, 1, 0, 5, 1, 2, 3, 4, 5, 0, 0, 0
    };
    EXPECT_EQ(expected, Stun::buildRequest(transaction, &token));

    auto noToken = Stun::buildRequest(transaction, nullptr);
    EXPECT_EQ(20u, noToken.size());
    EXPECT_EQ(0, noToken[2]);
    EXPECT_EQ(0, noToken[3]);
}

TEST(StunClient, DecodesRttRegistrationConfiguration)
{
    Json::Value stun(Json::objectValue);
    stun["host"] = "stun.example.test";
    stun["port"] = 3478;
    stun["token"] = "AQIDBAU=";
    const auto configuration = Stun::readConfiguration(stun);
    EXPECT_EQ("stun.example.test", configuration.host);
    EXPECT_EQ(3478, configuration.port);
    EXPECT_TRUE(configuration.hasToken);
    EXPECT_EQ((Stun::Bytes{1, 2, 3, 4, 5}), configuration.token);

    stun["token"] = "AQ?D";
    EXPECT_FALSE(Stun::readConfiguration(stun).hasToken);
    stun["port"] = 65536;
    EXPECT_TRUE(Stun::readConfiguration(stun).host.empty());
}

TEST(StunClient, ChecksRfc5769Fingerprint)
{
    const Stun::Bytes message{
        0x00, 0x01, 0x00, 0x58, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7, 0xa7, 0x01,
        0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae, 0x80, 0x22, 0x00, 0x10,
        0x53, 0x54, 0x55, 0x4e, 0x20, 0x74, 0x65, 0x73, 0x74, 0x20, 0x63, 0x6c,
        0x69, 0x65, 0x6e, 0x74, 0x00, 0x24, 0x00, 0x04, 0x6e, 0x00, 0x01, 0xff,
        0x80, 0x29, 0x00, 0x08, 0x93, 0x2f, 0xf9, 0xb1, 0x51, 0x26, 0x3b, 0x36,
        0x00, 0x06, 0x00, 0x09, 0x65, 0x76, 0x74, 0x6a, 0x3a, 0x68, 0x36, 0x76,
        0x59, 0x20, 0x20, 0x20, 0x00, 0x08, 0x00, 0x14, 0x9a, 0xea, 0xa7, 0x0c,
        0xbf, 0xd8, 0xcb, 0x56, 0x78, 0x1e, 0xf2, 0xb5, 0xb2, 0xd3, 0xf2, 0x49,
        0xc1, 0xb5, 0x71, 0xa2
    };
    EXPECT_EQ(0xe57a3bcfu, Stun::fingerprint(message.data(), message.size()));
}

TEST(StunClient, ParsesMappedAddressAndRejectsInvalidResponses)
{
    Stun::Bytes message{
        1, 1, 0, 20, 0x21, 0x12, 0xa4, 0x42,
        0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
        0, 0x20, 0, 8, 0, 1, 0xa1, 0x47, 0xe1, 0x12, 0xa6, 0x43,
        0x80, 0x28, 0, 4, 0, 0, 0, 0
    };
    const auto crc = Stun::fingerprint(message.data(), message.size() - 8);
    for (size_t i = 0; i < 4; ++i)
        message[message.size() - 4 + i] = static_cast<uint8_t>(crc >> (24 - 8 * i));

    Stun::Address mapped;
    ASSERT_TRUE(Stun::parseResponse(message.data(), message.size(), transaction, mapped));
    const std::array<uint8_t, 16> address{{192, 0, 2, 1}};
    EXPECT_EQ(address, mapped.bytes);
    EXPECT_EQ(32853, mapped.port);

    auto wrongTransaction = transaction;
    wrongTransaction[0] ^= 1;
    EXPECT_FALSE(Stun::parseResponse(message.data(), message.size(), wrongTransaction, mapped));
    EXPECT_FALSE(Stun::parseResponse(message.data(), message.size() - 1, transaction, mapped));

    message.back() ^= 1;
    EXPECT_FALSE(Stun::parseResponse(message.data(), message.size(), transaction, mapped));
    message[22] = 0xff;
    EXPECT_FALSE(Stun::parseResponse(message.data(), message.size(), transaction, mapped));

    const Stun::Bytes ipv6{
        1, 1, 0, 24, 0x21, 0x12, 0xa4, 0x42,
        0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
        0, 0x20, 0, 20, 0, 2, 0xa1, 0x47, 0x01, 0x13, 0xa9, 0xfa,
        0xa5, 0xd3, 0xf1, 0x79, 0xbc, 0x25, 0xf4, 0xb5, 0xbe, 0xd2, 0xb9, 0xd9
    };
    ASSERT_TRUE(Stun::parseResponse(ipv6.data(), ipv6.size(), transaction, mapped));
    const std::array<uint8_t, 16> address6{
        {0x20, 1, 0x0d, 0xb8, 0x12, 0x34, 0x56, 0x78, 0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}
    };
    EXPECT_EQ(address6, mapped.bytes);
    EXPECT_EQ(32853, mapped.port);
}

TEST(StunClient, ClassifiesMappingWithoutDisclosingAddresses)
{
    Stun::Address first;
    first.family = 1;
    first.bytes = {{192, 0, 2, 1}};
    first.port = 32853;
    auto different = first;
    ++different.port;

    const auto withdrew = Stun::summarize({}).toNatInfo();
    EXPECT_EQ("unknown", withdrew["mapping"].asString());
    EXPECT_FALSE(withdrew["udp"].asBool());
    const auto partial = Stun::summarize({first, Stun::Address{}}).toNatInfo();
    EXPECT_EQ("unknown", partial["mapping"].asString());
    EXPECT_TRUE(partial["udp"].asBool());

    const auto same = Stun::summarize({first, first}).toNatInfo();
    EXPECT_EQ("eim", same["mapping"].asString());
    EXPECT_EQ(1, same["v"].asInt());
    EXPECT_TRUE(same["udp"].asBool());
    EXPECT_EQ((Json::Value::Members{"crypto", "mapping", "udp", "v"}), same.getMemberNames());
    const auto crypto = same["crypto"];
    ASSERT_GE(crypto.size(), 1u);
    EXPECT_EQ("hmac-sha256", crypto[crypto.size() - 1].asString());
    namespace Packet = BrainCloud::DirectPacket;
    if (Packet::isSupported(Packet::Cipher::ChaCha20Poly1305))
    {
        ASSERT_EQ(2u, crypto.size());
        EXPECT_EQ("chacha20-poly1305", crypto[0u].asString());
    }
    else
    {
        EXPECT_EQ(1u, crypto.size());
    }
    EXPECT_EQ("apdm", Stun::summarize({first, different}).toNatInfo()["mapping"].asString());
}

TEST(DirectConnectSettings, OptInSurvivesCommunicationResetAndInitClearsIt)
{
    BrainCloud::BrainCloudClient client;
    auto* relay = client.getRelayService();
    EXPECT_FALSE(relay->isDirectConnectEnabled());
#if defined(TARGET_OS_IOS) && TARGET_OS_IOS
    const bool defaultLocalAddresses = false;
#else
    const bool defaultLocalAddresses = true;
#endif
    EXPECT_EQ(defaultLocalAddresses, relay->getDirectConnectLocalAddresses());
    relay->setDirectConnectLocalAddresses(!defaultLocalAddresses);
    relay->enableDirectConnect(true);
    EXPECT_EQ(Stun::supportsUdp(), relay->isDirectConnectEnabled());
    client.resetCommunication();
    EXPECT_EQ(Stun::supportsUdp(), relay->isDirectConnectEnabled());
    EXPECT_EQ(!defaultLocalAddresses, relay->getDirectConnectLocalAddresses());
    client.getRTTComms()->initialize();
    EXPECT_FALSE(relay->isDirectConnectEnabled());
    EXPECT_EQ(defaultLocalAddresses, relay->getDirectConnectLocalAddresses());
}
}
