// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "gtest/gtest.h"
#include "braincloud/BrainCloudClient.h"
#include "braincloud/BrainCloudRelay.h"
#include "braincloud/IRelaySystemCallback.h"

namespace
{
class StatusCallback : public BrainCloud::IRelaySystemCallback
{
public:
    void relaySystemCallback(const std::string& message) override
    {
        Json::Value event;
        if (Json::Reader().parse(message, event)) events.push_back(event);
    }

    std::vector<Json::Value> events;
};

TEST(DirectStatus, OptInDispatchesAnIdleSnapshotAndRegistrationRefreshesIt)
{
    BrainCloud::BrainCloudClient client;
    auto* relay = client.getRelayService();
    auto* comms = client.getRelayComms();
    StatusCallback first;
    StatusCallback replacement;

    EXPECT_FALSE(relay->isDirectStatusEnabled());
    relay->registerSystemCallback(&first);
    comms->runCallbacks();
    EXPECT_TRUE(first.events.empty());

    relay->enableDirectStatus(true);
    EXPECT_TRUE(relay->isDirectStatusEnabled());
    comms->runCallbacks();
    ASSERT_EQ(1u, first.events.size());
    const auto& idle = first.events.front();
    EXPECT_EQ("DIRECT_STATUS", idle["op"].asString());
    EXPECT_EQ("None", idle["stage"].asString());
    EXPECT_EQ("None", idle["networkTest"].asString());
    EXPECT_FALSE(idle["enabled"].asBool());
    EXPECT_FALSE(idle["udp"].asBool());
    EXPECT_EQ(-1, idle["msLeft"].asInt());
    EXPECT_TRUE(idle["peers"].isArray());
    EXPECT_TRUE(idle["peers"].empty());
    EXPECT_EQ((Json::Value::Members{"enabled", "msLeft", "networkTest", "op", "peers", "stage", "udp"}),
              idle.getMemberNames());
    comms->runCallbacks();
    EXPECT_EQ(1u, first.events.size());

    relay->registerSystemCallback(&replacement);
    comms->runCallbacks();
    ASSERT_EQ(1u, replacement.events.size());
    EXPECT_EQ(idle, replacement.events.front());
    relay->enableDirectStatus(false);
    relay->registerSystemCallback(&replacement);
    comms->runCallbacks();
    EXPECT_EQ(1u, replacement.events.size());
    EXPECT_FALSE(relay->isDirectStatusEnabled());
}
}
