// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include "braincloud/ServiceOperation.h"
#include "braincloud/internal/DirectPacket.h"
#include "braincloud/internal/DirectStatus.h"
#include "braincloud/internal/StunClient.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace BrainCloud
{
    struct DirectPeer
    {
        DirectPeer(std::string id, uint8_t netId, uint8_t self, DirectPacket::Cipher cipher,
                   const DirectPacket::PairKey& pairKey, const DirectPacket::Epoch& epoch);
        ~DirectPeer();

        DirectPacket::Bytes seal(const uint8_t* packet, size_t length);
        bool open(const uint8_t* datagram, size_t length, DirectPacket::Header& header,
                  DirectPacket::Bytes& packet);
        bool restartSender();
        bool hasAddressEpoch() const;
        uint32_t addressEpoch() const;
        void moveAddress(const StunClient::Address& from, const DirectPacket::Header& header);

        const std::string cxId;
        const uint8_t netId;
        StunClient::Address address;
        bool reached = false;
        int roundTripMs = 0;

    private:
        friend class DirectConnector;
        struct Crypto;
        std::unique_ptr<Crypto> m_crypto;
        std::vector<StunClient::Address> m_candidates;
        std::vector<std::pair<StunClient::Address, unsigned>> m_triggered;
        DirectPacket::Header m_addressHeader{};
        bool m_hasAddressEpoch = false;
    };

    struct DirectConnection
    {
        std::string lobbyId;
        std::string ownerCxId;
        std::shared_ptr<std::string> lobbyOwnerCxId = std::make_shared<std::string>();
        uint8_t netId = 0;
        bool resumed = false;
        int keepAliveRateSecs = 0;
        std::shared_ptr<StunClient::UdpSocket> socket;
        std::vector<std::unique_ptr<DirectPeer>> peers;
    };

    // Called from the RTT callback thread. The gathering worker owns its socket reference
    // until it finishes and never touches the connector or the SDK.
    class DirectConnector
    {
    public:
        using Post = std::function<void(const ServiceOperation&, const Json::Value&)>;
        explicit DirectConnector(Post post);
        ~DirectConnector();

        // Returns true to suppress the lobby event. DIRECT_CONNECT is delivered without pair keys.
        bool filterEvent(Json::Value& event, bool enabled, const StunClient::Configuration& stun,
                         bool includeLocal);
        static bool isPrivateEvent(const Json::Value& event);
        void update(bool enabled);
        void disconnect();
        DirectStatus status(std::chrono::steady_clock::time_point now) const;
        std::unique_ptr<DirectConnection> takeConnection(const std::string& lobbyId);

    private:
        using Clock = std::chrono::steady_clock;
        struct GatherJob;
        struct EarlyCandidates
        {
            std::string lobbyId;
            std::string cxId;
            std::vector<StunClient::Address> addresses;
        };
        struct Punch
        {
            DirectPeer* peer;
            Clock::time_point sent;
        };
        enum class State { Idle, Gathering, Punching, Connected };

        void begin(const Json::Value& data, bool enabled, const StunClient::Configuration& stun,
                   bool includeLocal);
        void candidates(const Json::Value& data);
        void roomReady(const Json::Value& data);
        void finishGathering();
        void pumpPackets();
        void handlePacket(const uint8_t* datagram, size_t size, const StunClient::Address& from);
        void sendPunch(DirectPeer& peer, const StunClient::Address& address, Clock::time_point now);
        void sendPacket(DirectPeer& peer, const StunClient::Address& address, uint8_t type, uint32_t id);
        void punch(Clock::time_point now);
        void report();
        void clearAttempt();
        void failAttempt(const char* note);
        DirectPeer* findPeer(const std::string& cxId);
        void addCandidates(DirectPeer& peer, const std::vector<StunClient::Address>& addresses);

        Post m_post;
        DirectStatus m_failedStatus;
        std::string m_lastNote;
        State m_state = State::Idle;
        std::unique_ptr<DirectConnection> m_connection;
        std::shared_ptr<GatherJob> m_job;
        std::vector<EarlyCandidates> m_early;
        std::string m_handedOverLobbyId;
        std::weak_ptr<std::string> m_handedOverOwner;
        std::map<uint32_t, Punch> m_punches;
        Json::Value m_results;
        uint32_t m_nextPunchId = 0;
        bool m_roomReady = false;
        Clock::time_point m_deadline{};
        Clock::time_point m_nextPunch{};
    };
}
