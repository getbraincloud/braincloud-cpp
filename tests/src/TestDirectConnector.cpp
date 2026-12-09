// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"
#include "braincloud/internal/DirectConnector.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace
{
using BrainCloud::DirectConnection;
using BrainCloud::DirectConnector;
using BrainCloud::DirectPeer;
using BrainCloud::ServiceOperation;
namespace Packet = BrainCloud::DirectPacket;
namespace Stun = BrainCloud::StunClient;

Json::Value invitation(int self, const char* other, int peer)
{
    Json::Value invite(Json::objectValue);
    invite["service"] = "lobby";
    invite["operation"] = "DIRECT_CONNECT";
    auto& data = invite["data"];
    data["lobbyId"] = "lobby-1";
    data["timeoutSecs"] = 5;
    data["cipher"] = "hmac-sha256";
    data["netId"] = self;
    data["ownerCxId"] = "first";
    Json::Value member(Json::objectValue);
    member["cxId"] = other;
    member["netId"] = peer;
    member["pairKey"] = "AAECAwQFBgcICQoLDA0ODw==";
    data["peers"].append(member);
    return invite;
}

Json::Value roomReady(const char* type)
{
    Json::Value event;
    event["service"] = "lobby";
    event["operation"] = "ROOM_READY";
    event["data"]["lobbyId"] = "lobby-1";
    event["data"]["connectData"]["type"] = type;
    event["data"]["connectData"]["keepAliveRateSecs"] = 20;
    return event;
}

TEST(DirectConnector, RefusesUnsupportedCipherAndReportsFallbackOnce)
{
    std::vector<Json::Value> reports;
    DirectConnector connector([&](const ServiceOperation& op, const Json::Value& data) {
        EXPECT_TRUE(op == ServiceOperation::DirectConnectResult);
        reports.push_back(data);
    });
    auto invite = invitation(0, "second", 1);
    invite["data"]["cipher"] = "unsupported";
    EXPECT_TRUE(DirectConnector::isPrivateEvent(invite));
    EXPECT_FALSE(connector.filterEvent(invite, true, {}, false));
    EXPECT_FALSE(invite["data"]["peers"][0u].isMember("pairKey"));
    EXPECT_EQ("second", invite["data"]["peers"][0u]["cxId"].asString());
    ASSERT_EQ(1u, reports.size());
    EXPECT_EQ("lobby-1", reports.front()["lobbyId"].asString());
    EXPECT_TRUE(reports.front()["peers"].isMember("second"));
    EXPECT_FALSE(reports.front()["peers"]["second"].asBool());

    auto relay = roomReady("relay");
    EXPECT_FALSE(connector.filterEvent(relay, true, {}, false));
    connector.update(true);
    EXPECT_FALSE(connector.takeConnection("lobby-1"));
    EXPECT_EQ(1u, reports.size());
    const auto status = connector.status(std::chrono::steady_clock::now());
    EXPECT_STREQ("Failed", status.stage);
    EXPECT_EQ("lobby-1", status.lobbyId);
    EXPECT_EQ(-1, status.msLeft);
}

TEST(DirectConnector, NeverDispatchesCandidatesToGameCallbacks)
{
    DirectConnector connector([](const ServiceOperation&, const Json::Value&) {
        ADD_FAILURE() << "Candidates alone do not start a handshake";
    });
    Json::Value candidate;
    candidate["service"] = "lobby";
    candidate["operation"] = "direct_connect_candidates";
    candidate["data"]["cxId"] = "second";
    candidate["data"]["lobbyId"] = "lobby-1";
    candidate["data"]["candidates"] = Json::Value(Json::arrayValue);
    EXPECT_TRUE(connector.filterEvent(candidate, false, {}, false));
    EXPECT_TRUE(connector.filterEvent(candidate, true, {}, false));
    connector.disconnect();
    EXPECT_FALSE(connector.takeConnection("lobby-1"));
}

TEST(DirectConnector, RejectsDuplicatePairKeysForDifferentPeers)
{
    int reports = 0;
    DirectConnector connector([&](const ServiceOperation& op, const Json::Value& data) {
        EXPECT_TRUE(op == ServiceOperation::DirectConnectResult);
        EXPECT_FALSE(data["peers"]["second"].asBool());
        EXPECT_FALSE(data["peers"]["third"].asBool());
        ++reports;
    });
    auto invite = invitation(0, "second", 1);
    auto duplicate = invite["data"]["peers"][0u];
    duplicate["cxId"] = "third";
    duplicate["netId"] = 2;
    invite["data"]["peers"].append(duplicate);
    EXPECT_FALSE(connector.filterEvent(invite, true, {}, false));
    EXPECT_EQ(1, reports);
}

TEST(DirectConnector, PeerAuthenticationRejectsReplayAndForgedEpoch)
{
    const Packet::PairKey secret{{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
    const Packet::Epoch epoch{{0x13, 0x12, 0x11, 0x10, 0, 0, 0, 1}};
    const auto cipher = Packet::Cipher::HmacSha256;
    DirectPeer sender("receiver", 1, 0, cipher, secret, epoch);
    DirectPeer receiver("sender", 0, 1, cipher, secret, epoch);
    const Packet::Bytes punch{16, 0, 0, 0, 1};
    auto first = sender.seal(punch.data(), punch.size());
    auto second = sender.seal(punch.data(), punch.size());
    auto third = sender.seal(punch.data(), punch.size());

    Packet::Header decoded{};
    Packet::Bytes opened;
    ASSERT_TRUE(receiver.open(first.data(), first.size(), decoded, opened));
    EXPECT_EQ(punch, opened);
    EXPECT_FALSE(receiver.open(first.data(), first.size(), decoded, opened));
    auto forged = third;
    ++forged[10];
    EXPECT_FALSE(receiver.open(forged.data(), forged.size(), decoded, opened));
    ASSERT_TRUE(receiver.open(third.data(), third.size(), decoded, opened));
    ASSERT_TRUE(receiver.open(second.data(), second.size(), decoded, opened));

    auto nextEpoch = epoch;
    ++nextEpoch[7];
    DirectPeer restarted("receiver", 1, 0, cipher, secret, nextEpoch);
    auto next = restarted.seal(punch.data(), punch.size());
    ASSERT_TRUE(receiver.open(next.data(), next.size(), decoded, opened));
    auto stale = sender.seal(punch.data(), punch.size());
    EXPECT_FALSE(receiver.open(stale.data(), stale.size(), decoded, opened));
}

void respondToStun(const Stun::UdpSocket& stun)
{
    // RFC IPv4 XOR-MAPPED-ADDRESS for the loopback request's source port.
    uint8_t request[1500];
    Stun::Address from;
    while (stun.receive(request, sizeof(request), from) >= 20)
    {
        uint8_t response[32] = {1, 1, 0, 12};
        std::copy_n(request + 4, 16, response + 4);
        response[21] = 0x20;
        response[23] = 8;
        response[25] = 1;
        response[26] = static_cast<uint8_t>(from.port >> 8) ^ response[4];
        response[27] = static_cast<uint8_t>(from.port) ^ response[5];
        for (size_t i = 0; i < 4; ++i) response[28 + i] = from.bytes[i] ^ response[4 + i];
        stun.send(response, sizeof(response), from);
    }
}

TEST(DirectConnectorSocket, PairsUsingEarlyCandidatesAndHandsOffAfterRoomReady)
{
    if (!Stun::supportsUdp()) return;
    Stun::UdpSocket stun;
    ASSERT_TRUE(stun.isValid());
    Stun::Configuration configuration;
    configuration.host = "127.0.0.1";
    configuration.port = stun.port();

    struct Output
    {
        Json::Value offered;
        Json::Value result;
        int reports = 0;
        void record(const ServiceOperation& op, const Json::Value& data)
        {
            if (op == ServiceOperation::SendDirectConnectCandidates) offered = data;
            if (op == ServiceOperation::DirectConnectResult)
            {
                result = data;
                ++reports;
            }
        }
    } first, second;
    DirectConnector a([&](const ServiceOperation& op, const Json::Value& data) { first.record(op, data); });
    DirectConnector b([&](const ServiceOperation& op, const Json::Value& data) { second.record(op, data); });

    auto deliver = [&](DirectConnector& to, const Json::Value& offered, const char* cxId) {
        Json::Value event;
        event["service"] = "lobby";
        event["operation"] = "DIRECT_CONNECT_CANDIDATES";
        event["data"] = offered;
        event["data"]["cxId"] = cxId;
        EXPECT_TRUE(to.filterEvent(event, true, configuration, false));
    };

    auto inviteA = invitation(0, "second", 1);
    auto inviteB = invitation(1, "first", 0);
    a.filterEvent(inviteA, true, configuration, false);
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    bool inviteBDelivered = false;
    bool candidatesBDelivered = false;
    while (Clock::now() < deadline && (!first.reports || !second.reports))
    {
        respondToStun(stun);
        a.update(true);
        b.update(true);
        if (!first.offered.isNull() && !inviteBDelivered)
        {
            deliver(b, first.offered, "first");
            b.filterEvent(inviteB, true, configuration, false);
            inviteBDelivered = true;
        }
        if (!second.offered.isNull() && !candidatesBDelivered)
        {
            deliver(a, second.offered, "second");
            candidatesBDelivered = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(1, first.reports);
    ASSERT_EQ(1, second.reports);
    ASSERT_TRUE(first.result["peers"]["second"].asBool());
    ASSERT_TRUE(second.result["peers"]["first"].asBool());

    EXPECT_FALSE(a.takeConnection("lobby-1"));
    auto ready = roomReady("direct");
    EXPECT_FALSE(a.filterEvent(ready, true, configuration, false));
    auto connection = a.takeConnection("lobby-1");
    ASSERT_NE(nullptr, connection.get());
    ASSERT_EQ(1u, connection->peers.size());
    EXPECT_EQ(20, connection->keepAliveRateSecs);
    ASSERT_EQ(1u, first.offered["candidates"].size());
    EXPECT_EQ(first.offered["candidates"][0u]["port"].asUInt(), connection->socket->port());
    EXPECT_EQ(second.offered["candidates"][0u]["port"].asUInt(), connection->peers.front()->address.port);

    auto fallback = roomReady("relay");
    b.filterEvent(fallback, true, configuration, false);
    b.filterEvent(ready, true, configuration, false);
    EXPECT_FALSE(b.takeConnection("lobby-1"));
    EXPECT_EQ(1, second.reports);
}
}
