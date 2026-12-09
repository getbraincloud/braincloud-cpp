// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"
#include "braincloud/BrainCloudClient.h"
#include "braincloud/BrainCloudRelay.h"
#include "braincloud/IRelayConnectCallback.h"

namespace
{
using BrainCloud::BrainCloudClient;
using BrainCloud::RelayConnectOptions;
using Type = BrainCloud::eRelayConnectionType;

const char* relay = R"({"operation":"ROOM_READY","data":{"lobbyId":"lobby","passcode":"pass",
"connectData":{"address":"203.0.113.5","ports":{"ws":9001,"tcp":9000,"udp":"9002"},
"secureUrl":"wss://relay.example.test:443/relay"}}})";

TEST(RelayRoomReady, SelectsTheHostedPortAndSecureUrl)
{
    BrainCloudClient client;
    const auto* api = client.getRelayService();
    Type type;
    RelayConnectOptions options;
    std::string error;
    ASSERT_TRUE(api->tryGetConnectOptionsFromRoomReady(Type::TCP, false, relay, type, options, error));
    EXPECT_EQ(Type::TCP, type);
    EXPECT_EQ(9000, options.port);
    EXPECT_EQ("203.0.113.5", options.host);
    EXPECT_EQ("pass", options.passcode);
    EXPECT_EQ("lobby", options.lobbyId);
    ASSERT_TRUE(api->tryGetConnectOptionsFromRoomReady(Type::UDP, false, relay, type, options, error));
    EXPECT_EQ(9002, options.port);
    ASSERT_TRUE(api->tryGetConnectOptionsFromRoomReady(Type::WS, true, relay, type, options, error));
    EXPECT_EQ(Type::WSS, type);
    EXPECT_EQ("wss://relay.example.test:443/relay", options.host);
    EXPECT_EQ(0, options.port);
    EXPECT_TRUE(options.ssl);
    EXPECT_FALSE(api->isConnected());
}

TEST(RelayRoomReady, SupportsDirectAndSinglePortHosts)
{
    BrainCloudClient client;
    const auto* api = client.getRelayService();
    Type type;
    RelayConnectOptions options;
    std::string error;
    const char* direct = R"({"lobbyId":"lobby","connectData":{"type":"direct"}})";
    ASSERT_TRUE(api->tryGetConnectOptionsFromRoomReady(Type::WS, true, direct, type, options, error));
    EXPECT_EQ(Type::DIRECT, type);
    EXPECT_EQ("lobby", options.lobbyId);
    EXPECT_TRUE(options.host.empty());
    EXPECT_TRUE(options.passcode.empty());

    for (const std::string key : {"gamelift", "i3d"})
    {
        const auto hosted = R"({"lobbyId":"lobby","passcode":"pass","connectData":{"address":"relay.example.test","ports":{")" +
            key + R"(":7777}}})";
        ASSERT_TRUE(api->tryGetConnectOptionsFromRoomReady(Type::UDP, false, hosted, type, options, error));
        EXPECT_EQ(Type::WS, type);
        EXPECT_EQ(7777, options.port);
        EXPECT_FALSE(api->tryGetConnectOptionsFromRoomReady(Type::UDP, true, hosted, type, options, error));
    }
}

TEST(RelayRoomReady, RefusesAnUnusableEventWithClientError)
{
    class Callback : public BrainCloud::IRelayConnectCallback
    {
    public:
        void relayConnectSuccess(const std::string&) override { ADD_FAILURE(); }
        void relayConnectFailure(const std::string& message) override { error = message; }
        std::string error;
    } callback;
    BrainCloudClient client;
    auto* api = client.getRelayService();
    api->connectFromRoomReady(Type::UDP, false, "malformed", &callback);
    Json::Value reply;
    ASSERT_TRUE(Json::Reader().parse(callback.error, reply));
    EXPECT_EQ(403, reply["status"].asInt());
    EXPECT_EQ(90300, reply["reason_code"].asInt());
    EXPECT_FALSE(api->isConnected());
    EXPECT_FALSE(api->resumeDirect());

    Type type;
    RelayConnectOptions options;
    std::string error;
    const char* wrongOperation = R"({"operation":"ROOM_ASSIGNED","lobbyId":"lobby","connectData":{"type":"direct"}})";
    EXPECT_FALSE(api->tryGetConnectOptionsFromRoomReady(Type::UDP, false, wrongOperation, type, options, error));
    const char* unsafeUrl = R"({"lobbyId":"lobby","passcode":"pass","connectData":{"secureUrl":"ws://relay.example.test"}})";
    EXPECT_FALSE(api->tryGetConnectOptionsFromRoomReady(Type::WS, true, unsafeUrl, type, options, error));
}
}
