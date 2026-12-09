// Copyright 2020 bitHeads, Inc. All Rights Reserved.

#pragma once

#if __APPLE__
    // for deployment TARGET_OS definitions
    #include "TargetConditionals.h"
#endif

#include "braincloud/RelayChannel.h"
#include "braincloud/RelayConnectionType.h"
#include "braincloud/internal/IRelaySocket.h"
#include "json/json.h"

#include <atomic>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <string>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include <unordered_map>

static const int MAX_RSMG_HISTORY = 50;

namespace BrainCloud
{
    class BrainCloudClient;
    class DirectMeshTransport;
    class IRelayConnectCallback;
    class IRelayCallback;
    class IRelaySystemCallback;
    class ISocket;

    class RelayComms
    {
    public:
        RelayComms(BrainCloudClient* client);
        virtual ~RelayComms();

        void initialize();
        bool isInitialized();
        void shutdown();
        void resetCommunication();
        void runCallbacks();
        void enableLogging(bool shouldEnable);

        void connect(eRelayConnectionType connectionType, const std::string& host, int port, const std::string& passcode, const std::string& lobbyId, IRelayConnectCallback* callback);
        void endMatch(const Json::Value& jsonPayload);
        void disconnect();
        bool isConnected() const;
        bool resumeDirect();
        void enableDirectStatus(bool enable);
        bool isDirectStatusEnabled() const;
        eRelayConnectionType getConnectionType() const;
        int getPing() const;
        void setPingInterval(int intervalMS);
        const std::string& getOwnerProfileId() const;
        const std::string& getProfileIdForNetId(int netId) const;
        int getNetIdForProfileId(const std::string& profileId) const;
        const std::string& getOwnerCxId() const;
        const std::string& getCxIdForNetId(int netId) const;
        int getNetIdForCxId(const std::string& cxId) const;
        void registerRelayCallback(IRelayCallback* callback);
        void deregisterRelayCallback();
        void registerSystemCallback(IRelaySystemCallback* callback);
        void deregisterSystemCallback();
        void send(const uint8_t* data, int size, uint64_t playerMask, bool reliable, bool ordered, eRelayChannel channel);

    private:
        static const int CHANNEL_COUNT = 4;

        enum class EventType
        {
            ConnectSuccess,
            ConnectFailure,
            Relay,
            System,
            DirectStatus
        };

        struct Event
        {
            EventType type;
            std::string message;
            int netId;
            std::vector<uint8_t> data;

            static int allocCount;
            Event() { ++allocCount; }
            ~Event() { --allocCount; }
        };

        struct ConnectOptions
        {
            std::string host;
            int port = 0;
            std::string passcode;
            std::string lobbyId;
        };

        struct Packet
        {
            int id;
            int netId;
            std::vector<uint8_t> data;
            double resendInterval;
            std::chrono::time_point<std::chrono::steady_clock> lastResendTime;
            std::chrono::time_point<std::chrono::steady_clock> timeSinceFirstSend;

            static int allocCount;
            Packet() { ++allocCount; }
            ~Packet() { --allocCount; }
        };

        template<typename T>
        class Pool final
        {
        public:
            ~Pool()
            {
                for (auto pT : m_all) delete pT;
            }

            T* alloc()
            {
                if (m_pool.empty())
                {
                    auto pT = new T();
                    m_all.push_back(pT);
                    return pT;
                }
                auto pT = m_pool.back();
                m_pool.pop_back();
                return pT;
            }

            size_t size() const
            {
                return m_all.size();
            }

            void free(T* pT)
            {
                m_pool.push_back(pT);
            }

            void reclaim()
            {
                m_pool = m_all;
            }

        private:
            std::vector<T*> m_pool;
            std::vector<T*> m_all;
        };

        void socketCleanup();

        void queueConnectSuccessEvent(const std::string& jsonString);
        void queueErrorEvent(const std::string& message);
        void queueSystemEvent(const std::string& jsonString, EventType type = EventType::System);
        void updateDirectStatus(std::chrono::steady_clock::time_point now);
        void queueRelayEvent(int netId, const uint8_t* pData, int size);
        Json::Value buildConnectionRequest();
        void sendPing();
        void sendRSMGAck(int rsmgPacketId);
        void sendAck(const uint8_t* data);
        void send(const uint8_t* data, int size);
        void send(int netId, const Json::Value& json);
        void send(int netId, const std::string& text);

        void onRecv(const uint8_t* data, int size);
        void onRSMG(const uint8_t* data, int size);
        void onSystemMessage(const Json::Value& json, const std::string& message);
        void onPONG();
        void onRelay(const uint8_t* data, int size);
        void onAck(const uint8_t* data);

        // Main objects/flags
        BrainCloudClient* m_client = nullptr;
        IRelaySocket* m_pSocket = nullptr;
        bool m_isInitialized = false;
        bool m_loggingEnabled = false;
        bool m_loggingPackets = true;

        // Connection
        eRelayConnectionType m_connectionType = eRelayConnectionType::INVALID;
        std::unique_ptr<DirectMeshTransport> m_directMesh;
        std::unique_ptr<DirectMeshTransport> m_heldDirectMesh;
        ConnectOptions m_connectOptions;
        bool m_isSocketConnected = false;
        bool m_resendConnectRequest = false;
        bool m_endMatchRequested = false;
        bool m_disconnectRequested = false;
        std::chrono::time_point<std::chrono::steady_clock> m_lastConnectResendTime;
        bool m_isConnected = false;

        // Events
        std::vector<Event*> m_events;
        std::vector<Event*> m_eventsCopy;
        IRelayConnectCallback* m_pRelayConnectCallback = nullptr;
        IRelayCallback* m_pRelayCallback = nullptr;
        IRelaySystemCallback* m_pSystemCallback = nullptr;
        bool m_directStatusEnabled = false;
        Json::Value m_lastDirectStatusKey;
        std::chrono::steady_clock::time_point m_lastDirectStatusCheck{};
        std::chrono::steady_clock::time_point m_lastDirectStatusEvent{};

        // Ping
        int m_ping = 999;
        std::chrono::seconds m_pingInterval;
        std::chrono::time_point<std::chrono::steady_clock> m_lastPingTime;
        std::chrono::time_point<std::chrono::steady_clock> m_lastRecvTime; // For UDP timeout

        // Profile/Cx/Net IDs
        int m_netId = -1;
        std::string m_cxId = "";
        std::string m_ownerProfileId = "";
        std::string m_ownerCxId = "";
        std::map<std::string, int> m_profileIdToNetId;
        std::map<int, std::string> m_netIdToProfileId;
        std::map<std::string, int> m_cxIdToNetId;
        std::map<int, std::string> m_netIdToCxId;

        // Packet ID/History
        std::vector<int> m_rsmgHistory;
        std::map<uint64_t, int> m_sendPacketId;
        std::map<uint64_t, int> m_recvPacketId;
        std::map<uint64_t, Packet*> m_reliables;
        std::map<uint64_t, std::vector<Packet*>> m_orderedReliablePackets;

        // Memory
        Pool<Event> m_eventPool;
        Pool<Packet> m_packetPool;

        // Tracking packet IDs for each player
        // index of array represents channel ids 0 to 3
        // TMap value has the player netId as the key
        // And the tracked packetId as the value
        // Data is structured this way because once it is used to update the client it will then be discarded
        std::vector<std::map<uint8_t, int>> m_trackedPacketIds;
    };
};
