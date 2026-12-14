// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"
#include "braincloud/internal/DirectMeshTransport.h"

#include <algorithm>
#include <thread>

namespace
{
using BrainCloud::DirectConnection;
using BrainCloud::DirectMeshTransport;
using BrainCloud::DirectPeer;
using BrainCloud::ServiceOperation;
namespace Packet = BrainCloud::DirectPacket;
namespace Stun = BrainCloud::StunClient;

const char* first = "app:first:conn";
const char* second = "app:second:conn";

std::unique_ptr<DirectConnection> connection(uint8_t self, uint8_t peer,
    const std::shared_ptr<Stun::UdpSocket>& local, const Stun::UdpSocket& remote)
{
    std::unique_ptr<DirectConnection> result(new DirectConnection());
    result->socket = local;
    result->netId = self;
    result->lobbyId = "lobby";
    result->keepAliveRateSecs = 5;
    result->ownerCxId = first;
    *result->lobbyOwnerCxId = first;
    const Packet::PairKey key{{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
    const Packet::Epoch epoch{{self, 0, 0, 0, 0, 0, 0, 1}};
    result->peers.emplace_back(new DirectPeer(peer == 0 ? first : second, peer, self,
        Packet::Cipher::HmacSha256, key, epoch));
    result->peers.front()->address = Stun::parseIPv4("127.0.0.1", remote.port());
    return result;
}

struct Output
{
    std::vector<std::string> events;
    std::vector<std::string> operations;
    std::vector<std::string> messages;
    std::vector<int> senders;

    void receive(int netId, const uint8_t* bytes, int count)
    {
        senders.push_back(netId);
        messages.emplace_back(bytes, bytes + count);
    }
};

std::unique_ptr<DirectMeshTransport> makeMesh(std::unique_ptr<DirectConnection> pair, const char* self, Output& out)
{
    return std::unique_ptr<DirectMeshTransport>(new DirectMeshTransport(std::move(pair), self, "6.2",
        [&](int net, const uint8_t* data, int size) { out.receive(net, data, size); },
        [&](const Json::Value& event) { out.events.push_back(event["op"].asString()); },
        [&](const ServiceOperation& operation, const Json::Value&) { out.operations.push_back(operation.getValue()); }));
}

using namespace std::chrono;

bool waitFor(const std::function<bool()>& ready)
{
    const auto deadline = DirectMeshTransport::Clock::now() + seconds(1);
    while (DirectMeshTransport::Clock::now() < deadline)
    {
        if (ready()) return true;
        std::this_thread::sleep_for(milliseconds(1));
    }
    return false;
}

struct Pair
{
    std::shared_ptr<Stun::UdpSocket> aSocket = std::make_shared<Stun::UdpSocket>();
    std::shared_ptr<Stun::UdpSocket> bSocket = std::make_shared<Stun::UdpSocket>();
    Output aOutput, bOutput;
    std::unique_ptr<DirectMeshTransport> a;
    std::unique_ptr<DirectMeshTransport> b;
    DirectMeshTransport::Clock::time_point now = DirectMeshTransport::Clock::now();

    bool start()
    {
        if (!aSocket->isValid() || !bSocket->isValid()) return false;
        a = makeMesh(connection(0, 1, aSocket, *bSocket), first, aOutput);
        b = makeMesh(connection(1, 0, bSocket, *aSocket), second, bOutput);
        a->start(now);
        b->start(now);
        return waitFor([&] {
            a->update(now);
            b->update(now);
            return aOutput.events.size() == 2 && bOutput.events.size() == 2;
        });
    }

    bool leaveFirst(DirectMeshTransport::Clock::time_point at)
    {
        a->disconnect(at);
        return waitFor([&] {
            b->update(at);
            return bOutput.events.size() >= 4;
        });
    }
};
TEST(DirectMeshSocket, DeliversReliableOrderedDataAndTransfersOwnerOnDisconnect)
{
    if (!Stun::supportsUdp()) return;
    auto aSocket = std::make_shared<Stun::UdpSocket>();
    auto bSocket = std::make_shared<Stun::UdpSocket>();
    ASSERT_TRUE(aSocket->isValid());
    ASSERT_TRUE(bSocket->isValid());
    Output aOutput, bOutput;
    auto a = makeMesh(connection(0, 1, aSocket, *bSocket), first, aOutput);
    auto b = makeMesh(connection(1, 0, bSocket, *aSocket), second, bOutput);
    using namespace std::chrono;
    const auto now = DirectMeshTransport::Clock::now();
    a->start(now);
    b->start(now);
    ASSERT_TRUE(waitFor([&] {
        a->update(now);
        b->update(now);
        return aOutput.events.size() == 2 && bOutput.events.size() == 2;
    }));
    EXPECT_EQ((std::vector<std::string>{"CONNECT", "CONNECT"}), aOutput.events);
    EXPECT_EQ((std::vector<std::string>{"CONNECT", "CONNECT"}), bOutput.events);
    EXPECT_EQ((std::vector<std::string>{"ROOM_KEEP_ALIVE"}), aOutput.operations);
    EXPECT_TRUE(bOutput.operations.empty());

    // Drop the first ordered datagram. The second must wait until the first is resent.
    const uint8_t one[] = {'1'};
    const uint8_t two[] = {'2'};
    a->send(one, sizeof(one), 2, true, true, 0, now);
    uint8_t drop[1500];
    Stun::Address sender;
    ASSERT_TRUE(waitFor([&] {
        return bSocket->receive(drop, sizeof(drop), sender) == Packet::OVERHEAD + 9 + sizeof(one);
    }));
    a->send(two, sizeof(two), 3, true, true, 0, now);
    // Varying the recipient mask creates a distinct stream. Use the same mask to test the gap.
    a->send(two, sizeof(two), 2, true, true, 0, now);
    ASSERT_TRUE(waitFor([&] {
        b->update(now);
        return !bOutput.messages.empty();
    }));
    ASSERT_EQ((std::vector<std::string>{"2"}), bOutput.messages);
    ASSERT_EQ((std::vector<std::string>{"2"}), aOutput.messages);
    a->update(now + milliseconds(1)); // take ACKs, leaving the dropped packet outstanding
    a->update(now + milliseconds(60));
    ASSERT_TRUE(waitFor([&] {
        b->update(now + milliseconds(60));
        return bOutput.messages.size() >= 3;
    }));
    EXPECT_EQ((std::vector<std::string>{"2", "1", "2"}), bOutput.messages);
    EXPECT_EQ((std::vector<int>{0, 0, 0}), bOutput.senders);

    a->disconnect(now + milliseconds(61));
    ASSERT_TRUE(waitFor([&] {
        b->update(now + milliseconds(61));
        return bOutput.events.size() >= 4;
    }));
    ASSERT_EQ((std::vector<std::string>{"CONNECT", "CONNECT", "DISCONNECT", "MIGRATE_OWNER"}), bOutput.events);
    b->endMatch(Json::Value(Json::objectValue), now + milliseconds(62));
    EXPECT_EQ("END_MATCH", bOutput.events.back());
    ASSERT_FALSE(bOutput.operations.empty());
    EXPECT_EQ("ROOM_STOPPED", bOutput.operations.back());
    b->update(now + seconds(6));
    EXPECT_TRUE(b->closed());
}

TEST(DirectMeshSocket, ResumesAPeerLostToSilenceAndResetsOrderedStreams)
{
    if (!Stun::supportsUdp()) return;
    Pair pair;
    ASSERT_TRUE(pair.start());
    EXPECT_FALSE(pair.a->resume(pair.now));
    const uint8_t before[] = {'1'};
    pair.a->send(before, sizeof(before), 2, true, true, 0, pair.now);
    ASSERT_TRUE(waitFor([&] {
        pair.b->update(pair.now);
        return pair.bOutput.messages.size() == 1;
    }));
    pair.a->update(pair.now);

    // No traffic on either socket for ten seconds. Drain anything sent before the outage.
    uint8_t stale[1500];
    Stun::Address from;
    while (pair.aSocket->receive(stale, sizeof(stale), from)) {}
    while (pair.bSocket->receive(stale, sizeof(stale), from)) {}
    const auto later = pair.now + seconds(11);
    pair.a->update(later);
    pair.b->update(later);
    EXPECT_NE(pair.aOutput.events.end(), std::find(pair.aOutput.events.begin(), pair.aOutput.events.end(), "DISCONNECT"));
    EXPECT_TRUE(pair.a->resume(later));
    ASSERT_TRUE(waitFor([&] {
        pair.b->update(later);
        pair.a->update(later);
        return std::count(pair.aOutput.events.begin(), pair.aOutput.events.end(), "CONNECT") == 3 &&
               std::count(pair.bOutput.events.begin(), pair.bOutput.events.end(), "CONNECT") == 3;
    }));
    const uint8_t after[] = {'2'};
    pair.a->send(after, sizeof(after), 2, true, true, 0, later);
    ASSERT_TRUE(waitFor([&] {
        pair.b->update(later);
        return pair.bOutput.messages.size() == 2;
    }));
    EXPECT_EQ((std::vector<std::string>{"1", "2"}), pair.bOutput.messages);
}

TEST(DirectMeshSocket, RejoinsTheSameSeatBeforeExpiry)
{
    if (!Stun::supportsUdp()) return;
    Pair pair;
    ASSERT_TRUE(pair.start());
    const auto leaving = pair.now + seconds(1);
    ASSERT_TRUE(pair.leaveFirst(leaving));
    EXPECT_FALSE(pair.a->resume(leaving));
    EXPECT_FALSE(pair.b->resume(leaving)); // A graceful departure is not a lost path.

    auto returned = pair.a->takeResumeTicket(leaving + seconds(59));
    ASSERT_NE(nullptr, returned.get());
    EXPECT_EQ("lobby", returned->lobbyId);
    EXPECT_EQ(pair.aSocket->port(), returned->socket->port());
    EXPECT_EQ(second, returned->ownerCxId);
    EXPECT_TRUE(returned->resumed);

    pair.a = makeMesh(std::move(returned), first, pair.aOutput);
    const auto back = leaving + seconds(59);
    pair.a->start(back);
    ASSERT_TRUE(waitFor([&] {
        pair.b->update(back);
        pair.a->update(back);
        return std::count(pair.bOutput.events.begin(), pair.bOutput.events.end(), "CONNECT") == 3 &&
               std::count(pair.aOutput.events.begin(), pair.aOutput.events.end(), "CONNECT") == 4;
    }));
}

TEST(DirectMeshSocket, DiscardsTheHeldSeatAtSixtySecondsOrAtEndMatch)
{
    if (!Stun::supportsUdp()) return;
    {
        Pair expired;
        ASSERT_TRUE(expired.start());
        ASSERT_TRUE(expired.leaveFirst(expired.now + seconds(1)));
        EXPECT_FALSE(expired.a->takeResumeTicket(expired.now + seconds(61)));
        EXPECT_TRUE(expired.a->closed());
    }
    {
        Pair ended;
        ASSERT_TRUE(ended.start());
        const auto leaving = ended.now + seconds(1);
        ASSERT_TRUE(ended.leaveFirst(leaving));
        ended.b->endMatch(Json::Value(Json::objectValue), leaving + seconds(1));
        ASSERT_TRUE(waitFor([&] {
            ended.b->update(leaving + seconds(1));
            ended.a->update(leaving + seconds(1));
            return ended.a->closed();
        }));
        EXPECT_FALSE(ended.a->takeResumeTicket(leaving + seconds(2)));
        EXPECT_FALSE(ended.b->resume(leaving + seconds(2)));
    }
}

TEST(DirectMeshSocket, ReportsConnectedQuietLostAndLeftPeerStates)
{
    if (!Stun::supportsUdp()) return;
    Pair pair;
    ASSERT_TRUE(pair.start());
    const auto current = pair.a->status(pair.now);
    EXPECT_STREQ("Connected", current.stage);
    ASSERT_EQ(1u, current.peers.size());
    EXPECT_STREQ("connected", current.peers[0].state);
    EXPECT_EQ(second, current.peers[0].cxId);
    EXPECT_EQ(1, current.peers[0].netId);
    EXPECT_EQ(0, current.peers[0].silentMs);

    const auto quiet = pair.a->status(pair.now + seconds(2));
    EXPECT_STREQ("quiet", quiet.peers[0].state);
    EXPECT_EQ(2000, quiet.peers[0].silentMs);

    uint8_t buffer[1500];
    Stun::Address from;
    while (pair.aSocket->receive(buffer, sizeof(buffer), from)) {}
    const auto lostAt = pair.now + seconds(10);
    pair.a->update(lostAt);
    const auto lost = pair.a->status(lostAt);
    EXPECT_STREQ("lost", lost.peers[0].state);
    EXPECT_EQ(-1, lost.peers[0].silentMs);

    Pair graceful;
    ASSERT_TRUE(graceful.start());
    const auto leavesAt = graceful.now + seconds(1);
    ASSERT_TRUE(graceful.leaveFirst(leavesAt));
    const auto departure = graceful.b->status(leavesAt);
    EXPECT_STREQ("left", departure.peers[0].state);
    EXPECT_EQ(-1, departure.peers[0].silentMs);
}

}
