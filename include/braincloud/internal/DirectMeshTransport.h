// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include "braincloud/internal/DirectConnector.h"

#include <deque>
#include <set>

namespace BrainCloud
{
    class DirectMeshTransport
    {
    public:
        using Clock = std::chrono::steady_clock;
        using Deliver = std::function<void(int, const uint8_t*, int)>;
        using System = std::function<void(const Json::Value&)>;

        DirectMeshTransport(std::unique_ptr<DirectConnection> connection, std::string self,
                            std::string version, Deliver deliver, System system, DirectConnector::Post post);
        void start(Clock::time_point now);
        void update(Clock::time_point now);
        void send(const uint8_t* data, size_t size, uint64_t mask, bool reliable, bool ordered,
                  unsigned channel, Clock::time_point now);
        void endMatch(const Json::Value& payload, Clock::time_point now);
        bool resume(Clock::time_point now);
        void disconnect(Clock::time_point now);
        const std::string& lobbyId() const;
        std::unique_ptr<DirectConnection> takeResumeTicket(Clock::time_point now);
        void setPingInterval(std::chrono::seconds interval);
        int ping() const;
        DirectStatus status(Clock::time_point now) const;
        bool closed() const;

    private:
        using Bytes = DirectPacket::Bytes;
        struct Pending
        {
            Bytes packet;
            Clock::time_point firstSent;
            Clock::time_point nextSend;
            int interval;
        };
        struct Ordered
        {
            int last = 0xfff;
            std::map<int, Bytes> held;
        };
        enum class Health { Waiting, Active, Quiet, TimedOut };
        struct Peer
        {
            explicit Peer(DirectPeer* connection) : connection(connection), roundTrip(connection->roundTripMs) {}
            Health health(Clock::time_point now, Clock::time_point started) const;
            DirectPeer* connection;
            Clock::time_point lastHeard{};
            bool connected = false;
            bool lost = false;
            bool leftGracefully = false;
            bool leftTogether = false;
            bool resumed = false;
            Clock::time_point lostAt{};
            uint32_t epochAtLoss = 0;
            int roundTrip;
            std::map<uint64_t, uint16_t> sendIds;
            std::map<uint64_t, Pending> pending;
            std::map<uint64_t, Ordered> ordered;
            std::deque<uint64_t> unorderedHistory;
            std::set<uint64_t> unorderedSeen;
            std::deque<uint16_t> controlsSeen;
            size_t heldCount = 0;
        };
        struct Control
        {
            Pending pending;
            std::set<uint8_t> awaiting;
        };

        void receive(Clock::time_point now);
        void handle(Peer& peer, Bytes& packet, Clock::time_point now);
        void onRelay(Peer& peer, const Bytes& packet);
        void deliver(Peer& peer, const Bytes& packet);
        void sendTo(Peer& peer, const Bytes& packet);
        void pingPeers(Clock::time_point now);
        void emitConnect(const std::string& cxId, uint8_t netId, bool local);
        void lose(Peer& peer, bool graceful, Clock::time_point now);
        void resetPeerChannel(Peer& peer);
        void resumePeer(Peer& peer);
        void keepMappings(Clock::time_point now);
        void noteSimultaneousDeparture(Peer& peer, Clock::time_point now);
        bool allPeersLost() const;
        void elect(Clock::time_point now);
        std::string lowestConnected(const std::string& except) const;
        void chooseOwner(const std::string& owner);
        void sendControl(uint8_t type, const Bytes& body, Clock::time_point now);
        void updateControls(Clock::time_point now);
        bool acknowledgeControl(Peer& peer, const Bytes& packet);
        void finishMatch(const Json::Value& payload, Clock::time_point now, bool received);
        void roomStopped();
        void postLobby(const ServiceOperation& operation);

        std::unique_ptr<DirectConnection> m_connection;
        std::string m_self;
        std::string m_version;
        std::string m_lastNote;
        std::string m_owner;
        Deliver m_deliver;
        System m_system;
        DirectConnector::Post m_post;
        std::vector<Peer> m_peers;
        std::map<uint16_t, Control> m_controls;
        uint16_t m_controlId = 0;
        std::chrono::seconds m_pingInterval{1};
        Clock::time_point m_started{};
        Clock::time_point m_nextPing{};
        Clock::time_point m_nextKeepAlive{};
        Clock::time_point m_closeAt{};
        Clock::time_point m_nextKeepMapping{};
        Clock::time_point m_leftTogetherUntil{};
        bool m_holdingSeat = false;
        bool m_closing = false;
        bool m_stopped = false;
        bool m_ownerElected = false;
        bool m_ownershipConfirmed = true;
        bool m_lastLossGraceful = false;
        std::string m_pendingEndFrom;
        Json::Value m_pendingEnd;
    };
}
