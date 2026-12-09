// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/BrainCloudClient.h"
#include "braincloud/IRelayConnectCallback.h"
#include "braincloud/IRelayCallback.h"
#include "braincloud/IRelaySystemCallback.h"

#include "braincloud/internal/IRelayTCPSocket.h"
#include "braincloud/internal/IRelayUDPSocket.h"
#if (!defined(TARGET_OS_WATCH) || TARGET_OS_WATCH == 0)
#include "braincloud/internal/IWebSocket.h"
#include "braincloud/internal/IRelayWSSocket.h"
#endif
#include "braincloud/internal/RelayComms.h"
#include "braincloud/internal/DirectMeshTransport.h"

#include <algorithm>
#include <iostream>
#include <cstring>
#include <chrono>
#if !defined(WIN32)
#include <arpa/inet.h>
#endif

#define VERBOSE_LOG 0

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#endif

static const int CONTROL_BYTES_SIZE = 1;
static const int MAX_PACKET_ID_HISTORY = 60 * 10; // So we last 10 seconds at 60 fps

static const int MAX_PLAYERS = 40;
static const int INVALID_NET_ID = MAX_PLAYERS;

// Messages sent from Client to Relay-Server
static const int CL2RS_CONNECT = 0;
static const int CL2RS_DISCONNECT = 1;
static const int CL2RS_RELAY = 2;
static const int CL2RS_ACK = 3;
static const int CL2RS_PING = 4;
static const int CL2RS_RSMG_ACK = 5;
static const int CL2RS_ENDMATCH = 6;

// Messages sent from Relay-Server to Client
static const int RS2CL_RSMG = 0;
static const int RS2CL_DISCONNECT = 1;
static const int RS2CL_RELAY = 2;
static const int RS2CL_ACK = 3;
static const int RS2CL_PONG = 4;

static const int RELIABLE_BIT = 0x8000;
static const int ORDERED_BIT = 0x4000;

static const long CONNECT_RESEND_INTERVAL_MS = 2000;
static const long MAX_RELIABLE_RESEND_INTERVAL_MS = 500;

static const int MAX_PACKET_ID = 0xFFF;
static const int PACKET_LOWER_THRESHOLD = MAX_PACKET_ID * 25 / 100;
static const int PACKET_HIGHER_THRESHOLD = MAX_PACKET_ID * 75 / 100;

static const int MAX_PACKET_SIZE = 1024;
static const int TIMEOUT_SECONDS = 10;

static const double RELIABLE_RESEND_INTERVALS[] = {
    50.0, 50.0, // High priority 1 and 2
    150.0,      // Normal priority
    500.0       // Low priority
};

static std::string extractProfileIdFromCxId(const std::string &cxId)
{
    auto first = cxId.find_first_of(':');
    auto last = cxId.find_last_of(':');
    if (first == last)
        return ""; // If : not found, it should it npos for both too.
    if (last - first < 2)
        return "";

    return cxId.substr(first + 1, last - first - 1);
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace BrainCloud
{
    int RelayComms::Event::allocCount = 0;
    int RelayComms::Packet::allocCount = 0;

    RelayComms::RelayComms(BrainCloudClient *client)
        : m_client(client), m_isInitialized(false)
    {
        m_isConnected = false;
        m_isSocketConnected = false;
        m_pingInterval = std::chrono::seconds(1);
    }

    RelayComms::~RelayComms()
    {
        socketCleanup();
    }

    void RelayComms::initialize()
    {
        enableDirectStatus(false);
        m_isInitialized = true;
    }

    bool RelayComms::isInitialized()
    {
        return m_isInitialized;
    }

    void RelayComms::shutdown()
    {
        resetCommunication();
        m_isInitialized = false;
    }

    void RelayComms::resetCommunication()
    {
        m_heldDirectMesh.reset();
        socketCleanup();
    }

    void RelayComms::enableLogging(bool shouldEnable)
    {
        m_loggingEnabled = shouldEnable;
    }

    void RelayComms::connect(eRelayConnectionType connectionType, const std::string &host, int port, const std::string &passcode, const std::string &lobbyId, IRelayConnectCallback *callback)
    {
        if (!m_client->isAuthenticated() || m_client->isKillswitchEngaged())
        {
            printf("Relay: Connect called before calling authentication request. Disabling Relay.");
            m_pRelayConnectCallback = callback;
            m_endMatchRequested = false;
            m_disconnectRequested = false;
            queueErrorEvent("Relay: Connect called before calling authentication request. Disabling Relay.");
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (m_directMesh && !m_endMatchRequested)
        {
            if (connectionType == eRelayConnectionType::DIRECT && m_directMesh->lobbyId() == lobbyId)
            {
                m_pRelayConnectCallback = callback;
                return;
            }
            m_directMesh->disconnect(now);
        }
        if (m_pSocket || m_directMesh) socketCleanup();

        m_connectionType = connectionType;
        m_connectOptions.host = host;
        m_connectOptions.port = port;
        m_connectOptions.passcode = passcode;
        m_connectOptions.lobbyId = lobbyId;
        m_pRelayConnectCallback = callback;
        m_endMatchRequested = false;
        m_disconnectRequested = false;
        m_ping = 999;
        m_netId = -1;
        m_ownerProfileId.clear();
        m_profileIdToNetId.clear();
        m_netIdToProfileId.clear();
        m_ownerCxId.clear();
        m_cxIdToNetId.clear();
        m_netIdToCxId.clear();
        m_sendPacketId.clear();
        m_recvPacketId.clear();
        m_reliables.clear();
        m_orderedReliablePackets.clear();
        // A callback can start a new connection while the previous event batch is being delivered.
        for (auto* event : m_events) m_eventPool.free(event);
        m_events.clear();
        m_packetPool.reclaim();
        m_rsmgHistory.clear();
        m_trackedPacketIds.clear();
        m_trackedPacketIds.resize(4);

        switch (m_connectionType)
        {
        case eRelayConnectionType::DIRECT:
        {
            auto connection = m_client->getRTTComms()->takeDirectConnection(lobbyId);
            if (!connection && m_heldDirectMesh && m_heldDirectMesh->lobbyId() == lobbyId)
                connection = m_heldDirectMesh->takeResumeTicket(now);
            m_heldDirectMesh.reset();
            if (!connection)
            {
                m_connectionType = eRelayConnectionType::INVALID;
                queueErrorEvent("Relay: no paired Direct Connect socket for this lobby");
                break;
            }
            m_cxId = m_client->getRttConnectionId();
            m_directMesh.reset(new DirectMeshTransport(std::move(connection), m_cxId,
                m_client->getBrainCloudClientVersion(),
                [this](int netId, const uint8_t* data, int size) { queueRelayEvent(netId, data, size); },
                [this](const Json::Value& message) {
                    onSystemMessage(message, Json::FastWriter().write(message));
                },
                [this](const ServiceOperation& operation, const Json::Value& data) {
                    if (m_client->isAuthenticated())
                        m_client->sendRequest(new ServerCall(ServiceName::Lobby, operation, data, nullptr));
                }));
            m_directMesh->setPingInterval(m_pingInterval);
            m_directMesh->start(now);
            break;
        }
        case eRelayConnectionType::TCP:
        {
            m_pSocket = IRelayTCPSocket::create(host, port, MAX_PACKET_SIZE);
            break;
        }
        case eRelayConnectionType::UDP:
        {
            m_pSocket = IRelayUDPSocket::create(host, port, MAX_PACKET_SIZE);
            m_lastRecvTime = std::chrono::steady_clock::now();
            break;
        }
#if (!defined(TARGET_OS_WATCH) || TARGET_OS_WATCH == 0)
        case eRelayConnectionType::WS:
        {
            m_pSocket = IRelayWSSocket::create(host, port, MAX_PACKET_SIZE, false);
            break;
        }
        case eRelayConnectionType::WSS:
        {
            m_pSocket = IRelayWSSocket::create(host, port, MAX_PACKET_SIZE, true);
            break;
        }
#endif
        default:
        {
            socketCleanup();
            queueErrorEvent("Protocol Unimplemented");
            break;
        }
        }
    }

    void RelayComms::endMatch(const Json::Value &jsonPayload)
    {
        if (m_directMesh)
        {
            m_directMesh->endMatch(jsonPayload, std::chrono::steady_clock::now());
            return;
        }
        if (!m_isSocketConnected)
            return;

        send(CL2RS_ENDMATCH, jsonPayload);
    }

    void RelayComms::disconnect()
    {
        if (m_directMesh)
        {
            // END_MATCH retains its socket briefly to finish sending acknowledgements.
            if (m_endMatchRequested) return;
            m_directMesh->disconnect(std::chrono::steady_clock::now());
            m_heldDirectMesh = std::move(m_directMesh);
            socketCleanup();
            return;
        }
        if (!m_isSocketConnected)
            return;

        // The server closes the socket in response; don't report that as a failure
        m_disconnectRequested = true;
        send(CL2RS_DISCONNECT, std::string(""));
    }

    void RelayComms::socketCleanup()
    {
        m_isConnected = false;
        m_isSocketConnected = false;
        m_resendConnectRequest = false;
        m_connectionType = eRelayConnectionType::INVALID;
        m_directMesh.reset();

        // Close socket
        delete m_pSocket;
        m_pSocket = nullptr;

        m_sendPacketId.clear();
        m_recvPacketId.clear();

        m_rsmgHistory.clear();
        m_reliables.clear();
        m_orderedReliablePackets.clear();
        m_packetPool.reclaim();
    }

    bool RelayComms::isConnected() const
    {
        return m_isConnected;
    }

    bool RelayComms::resumeDirect()
    {
        return m_directMesh && m_isConnected && m_directMesh->resume(std::chrono::steady_clock::now());
    }

    eRelayConnectionType RelayComms::getConnectionType() const
    {
        return m_connectionType;
    }

    int RelayComms::getPing() const
    {
        return m_directMesh ? m_directMesh->ping() : m_ping;
    }

    void RelayComms::setPingInterval(int intervalSeconds)
    {
        if (intervalSeconds > 999)
        {
            intervalSeconds /= 1000;
        }
        m_pingInterval = std::chrono::seconds(intervalSeconds);
        if (m_directMesh) m_directMesh->setPingInterval(m_pingInterval);
    }

    const std::string &RelayComms::getOwnerProfileId() const
    {
        return m_ownerProfileId;
    }

    const std::string &RelayComms::getOwnerCxId() const
    {
        return m_ownerCxId;
    }

    const std::string &RelayComms::getProfileIdForNetId(int netId) const
    {
        auto it = m_netIdToProfileId.find(netId);
        if (it == m_netIdToProfileId.end())
        {
            static std::string empty;
            return empty;
        }
        return it->second;
    }

    int RelayComms::getNetIdForProfileId(const std::string &profileId) const
    {
        auto it = m_profileIdToNetId.find(profileId);
        if (it == m_profileIdToNetId.end())
            return INVALID_NET_ID;
        return it->second;
    }

    const std::string &RelayComms::getCxIdForNetId(int netId) const
    {
        auto it = m_netIdToCxId.find(netId);
        if (it == m_netIdToCxId.end())
        {
            static std::string empty;
            return empty;
        }
        return it->second;
    }

    int RelayComms::getNetIdForCxId(const std::string &cxId) const
    {
        auto it = m_cxIdToNetId.find(cxId);
        if (it == m_cxIdToNetId.end())
            return INVALID_NET_ID;
        return it->second;
    }

    void RelayComms::registerRelayCallback(IRelayCallback *callback)
    {
        m_pRelayCallback = callback;
    }

    void RelayComms::deregisterRelayCallback()
    {
        m_pRelayCallback = nullptr;
    }

    void RelayComms::registerSystemCallback(IRelaySystemCallback *callback)
    {
        m_pSystemCallback = callback;
        m_lastDirectStatusKey = Json::Value();
    }

    void RelayComms::deregisterSystemCallback()
    {
        m_pSystemCallback = nullptr;
    }

    void RelayComms::enableDirectStatus(bool enable)
    {
        m_directStatusEnabled = enable;
        m_lastDirectStatusKey = Json::Value();
    }

    bool RelayComms::isDirectStatusEnabled() const
    {
        return m_directStatusEnabled;
    }

    void RelayComms::updateDirectStatus(std::chrono::steady_clock::time_point now)
    {
        if (!m_directStatusEnabled || !m_pSystemCallback) return;
        if (!m_lastDirectStatusKey.isNull() && now - m_lastDirectStatusCheck < std::chrono::milliseconds(100))
            return;
        m_lastDirectStatusCheck = now;

        const auto* rtt = m_client->getRTTComms();
        auto direct = m_directMesh && m_isConnected ? m_directMesh->status(now) : rtt->getDirectAttemptStatus(now);
        std::sort(direct.peers.begin(), direct.peers.end(), [](const DirectPeerStatus& a, const DirectPeerStatus& b) {
            return a.netId < b.netId;
        });

        Json::Value event(Json::objectValue);
        rtt->fillDirectNetworkStatus(event);
        event["op"] = "DIRECT_STATUS";
        event["stage"] = direct.stage;
        if (!direct.lobbyId.empty()) event["lobbyId"] = direct.lobbyId;
        if (!direct.lastEvent.empty()) event["lastEvent"] = direct.lastEvent;

        // RTT and timers refresh at most once a second. Stage and peer state changes
        // use the shorter check interval, so a busy link does not publish every frame.
        Json::Value key = event;
        key["peers"] = Json::Value(Json::arrayValue);
        for (const auto& peer : direct.peers)
        {
            Json::Value entry;
            entry["netId"] = peer.netId;
            entry["state"] = peer.state;
            key["peers"].append(entry);
        }

        const std::string stage = direct.stage;
        const bool timed = stage == "Gathering" || stage == "Punching" || stage == "Connected";
        if (key == m_lastDirectStatusKey && (!timed || now - m_lastDirectStatusEvent < std::chrono::seconds(1)))
            return;

        m_lastDirectStatusKey = std::move(key);
        m_lastDirectStatusEvent = now;
        event["msLeft"] = direct.msLeft;
        event["peers"] = Json::Value(Json::arrayValue);
        for (const auto& peer : direct.peers)
        {
            Json::Value entry;
            entry["cxId"] = peer.cxId;
            const auto profile = extractProfileIdFromCxId(peer.cxId);
            if (!profile.empty()) entry["profileId"] = profile;
            entry["netId"] = peer.netId;
            entry["state"] = peer.state;
            entry["rttMs"] = peer.rttMs;
            entry["silentMs"] = peer.silentMs;
            event["peers"].append(entry);
        }
        queueSystemEvent(Json::FastWriter().write(event), EventType::DirectStatus);
    }

    Json::Value RelayComms::buildConnectionRequest()
    {
        Json::Value request;

        m_cxId = m_client->getRTTService()->getRTTConnectionId();

        request["lobbyId"] = m_connectOptions.lobbyId;
        request["cxId"] = m_cxId;
        request["passcode"] = m_connectOptions.passcode;
        request["version"] = m_client->getBrainCloudClientVersion();

        return request;
    }

    void RelayComms::send(const uint8_t *data, int size, uint64_t playerMask, bool reliable, bool ordered, eRelayChannel channel)
    {
        if (!isConnected())
            return;
        if (playerMask == 0)
            return;
        if (size > MAX_PACKET_SIZE)
        {
            if (m_directMesh) m_directMesh->disconnect(std::chrono::steady_clock::now());
            socketCleanup();
            queueErrorEvent("Relay Error: Packet is too big " + std::to_string(size) + " > max " + std::to_string(MAX_PACKET_SIZE));
            return;
        }

        if (m_directMesh)
        {
            if (size >= 0)
                m_directMesh->send(data, static_cast<size_t>(size), playerMask, reliable, ordered,
                    static_cast<unsigned>(channel), std::chrono::steady_clock::now());
            return;
        }

        // Allocate buffer
        auto totalSize = size + 11;
        auto pPacket = m_packetPool.alloc();
        pPacket->data.resize(totalSize);

        // Size
        auto len = htons((u_short)totalSize);
        memcpy(pPacket->data.data(), &len, 2);

        // NetId
        pPacket->data[2] = (uint8_t)CL2RS_RELAY;

        // Reliable header
        uint16_t rh = 0;
        if (reliable)
            rh |= RELIABLE_BIT;
        if (ordered)
            rh |= ORDERED_BIT;
        rh |= ((uint16_t)channel << 12) & 0x3000;

        // Store inverted player mask
        uint64_t _playerMask = 0;
        for (uint64_t i = 0, len = (uint64_t)MAX_PLAYERS; i < len; ++i)
        {
            _playerMask |= ((playerMask >> ((uint64_t)MAX_PLAYERS - i - 1)) & 1) << i;
        }
        _playerMask = (_playerMask << 8) & 0x0000FFFFFFFFFF00;

        // AckId without packet id
        uint64_t ackIdWithoutPacketId = (((uint64_t)rh << 48) & 0xFFFF000000000000) | _playerMask;

        // Packet Id
        int packetId = 0;
        auto it = m_sendPacketId.find(ackIdWithoutPacketId);
        if (it != m_sendPacketId.end())
        {
            packetId = it->second;
        }
        m_sendPacketId[ackIdWithoutPacketId] = (packetId + 1) & MAX_PACKET_ID;

        // Add packet id to the header, then encode
        rh |= packetId;

        auto rhBE = htons((u_short)rh);
        auto playerMask0BE = (uint64_t)ntohs((u_short)((_playerMask >> 32) & 0xFFFF));
        auto playerMask1BE = (uint64_t)ntohs((u_short)((_playerMask >> 16) & 0xFFFF));
        auto playerMask2BE = (uint64_t)ntohs((u_short)((_playerMask) & 0xFFFF));
        memcpy(pPacket->data.data() + 3, &rhBE, 2);
        memcpy(pPacket->data.data() + 5, &playerMask0BE, 2);
        memcpy(pPacket->data.data() + 7, &playerMask1BE, 2);
        memcpy(pPacket->data.data() + 9, &playerMask2BE, 2);

        // Rest of data
        memcpy(pPacket->data.data() + 11, data, size);

        // Send
        send(pPacket->data.data(), (int)pPacket->data.size());

        // UDP, store reliable in send map
        uint64_t mask = playerMask;
        uint64_t toNetId = 0;

        while ((mask & 1) == 0)
        {
            mask >>= 1;
            ++toNetId;
        }

        if (reliable)
        {
            pPacket->id = packetId;
            pPacket->lastResendTime = std::chrono::steady_clock::now();
            pPacket->timeSinceFirstSend = pPacket->lastResendTime;
            pPacket->resendInterval = RELIABLE_RESEND_INTERVALS[(int)channel];
            uint64_t ackId = *(uint64_t *)(pPacket->data.data() + 3);
            m_reliables[ackId] = pPacket;
            if (m_loggingEnabled && m_loggingPackets)
            {
                std::cout << "<<< send on channel: " << static_cast<int>(channel) << " from netId: " << static_cast<int>(m_netId) << " to netId: " << toNetId << " packet: " << packetId << " " << ackId << std::endl;
            }
        }
        else
        {
            if (m_loggingEnabled && m_loggingPackets)
            {
                uint64_t ackId = *(uint64_t *)(pPacket->data.data() + 3);
                std::cout << "<<< send on channel: " << static_cast<int>(channel) << " from netId: " << static_cast<int>(m_netId) << " to netId: " << toNetId << " packet: " << packetId << " " << ackId << std::endl;
            }
            m_packetPool.free(pPacket);
        }
    }

    void RelayComms::sendPing()
    {
        m_lastPingTime = std::chrono::steady_clock::now();

        uint8_t data[5];
        *(uint16_t *)(data) = (uint16_t)htons((u_short)5);
        data[2] = CL2RS_PING;
        *(uint16_t *)(data + 3) = (uint16_t)htons((u_short)m_ping);
        send(data, 5);
    }

    void RelayComms::send(int netId, const Json::Value &json)
    {
        Json::FastWriter writer;
        send(netId, writer.write(json));
    }

    void RelayComms::send(int netId, const std::string &text)
    {
#if VERBOSE_LOG
        if (m_loggingEnabled)
        {
            std::cout << "RELAY SEND: " << text << std::endl;
        }
#endif

        auto totalSize = text.length() + 3;
        std::vector<uint8_t> buffer(totalSize);
        auto len = htons((u_short)totalSize);
        memcpy(buffer.data(), &len, 2);
        buffer[2] = (uint8_t)netId;
        memcpy(buffer.data() + 3, text.data(), text.length());
        send(buffer.data(), (int)buffer.size());
    }

    void RelayComms::send(const uint8_t *data, int size)
    {
        if (m_pSocket)
        {
            m_pSocket->send(data, size);
        }
    }

    void RelayComms::onRecv(const uint8_t *data, int size)
    {
        m_lastRecvTime = std::chrono::steady_clock::now();

        if (size < 3)
        {
            socketCleanup();
            queueErrorEvent("Relay Recv Error: packet cannot be smaller than 3 bytes");
            return;
        }

        int _size = (int)ntohs(*(u_short *)data);
        int controlByte = (int)data[2];

        if (_size < size)
        {
            socketCleanup();
            queueErrorEvent("Relay Recv Error: Packet is smaller than header's size");
            return;
        }

        if (controlByte == RS2CL_RSMG)
        {
            if (size < 5)
            {
                socketCleanup();
                queueErrorEvent("Relay Recv Error: RSMG cannot be smaller than 5 bytes");
                return;
            }
            onRSMG(data + 3, size - 3);
        }
        else if (controlByte == RS2CL_DISCONNECT)
        {
            socketCleanup();
            queueErrorEvent("Relay: Disconnected by server");
        }
        else if (controlByte == RS2CL_PONG)
        {
            onPONG();
        }
        else if (controlByte == RS2CL_ACK)
        {
            if (size < 11)
            {
                socketCleanup();
                queueErrorEvent("Relay Recv Error: ack packet cannot be smaller than 5 bytes");
                return;
            }
            if (m_connectionType == eRelayConnectionType::UDP)
            {
                onAck(data + 3);
            }
        }
        else if (controlByte == RS2CL_RELAY)
        {
            if (size < 11)
            {
                socketCleanup();
                queueErrorEvent("Relay Recv Error: relay packet cannot be smaller than 5 bytes");
                return;
            }
            onRelay(data + 3, size - 3);
        }
        else
        {
            socketCleanup();
            queueErrorEvent("Relay Recv Error: Unknown control byte: " + std::to_string(controlByte));
        }
    }

    void RelayComms::sendRSMGAck(int rsmgPacketId)
    {
#if VERBOSE_LOG
        if (m_loggingEnabled)
        {
            std::cout << "#RELAY SEND: RSMG ACK" << std::endl;
        }
#endif

        uint8_t data[5];
        *(uint16_t *)(data) = (uint16_t)htons((u_short)5);
        data[2] = CL2RS_RSMG_ACK;
        *(uint16_t *)(data + 3) = (uint16_t)htons((u_short)rsmgPacketId);
        send(data, 5);
    }

    void RelayComms::sendAck(const uint8_t *data)
    {
        uint8_t _data[11];
        *(uint16_t *)(_data) = (uint16_t)htons((u_short)11);
        _data[2] = CL2RS_ACK;
        memcpy(_data + 3, data, 8);
        send(_data, 11);
    }

    void RelayComms::onRSMG(const uint8_t *data, int size)
    {
        int rsmgPacketId = (int)ntohs(*(u_short *)data);

        std::string jsonString((char *)data + 2, (char *)data + size);
        if (m_loggingEnabled)
        {
            std::cout << "RELAY System Msg: " << jsonString << std::endl;
        }

        if (m_connectionType == eRelayConnectionType::UDP)
        {
            // Send ack, always. Even if we already received it
            sendRSMGAck(rsmgPacketId);

            // If already received, we ignore
            for (int packetId : m_rsmgHistory)
            {
                if (packetId == rsmgPacketId)
                {
#if VERBOSE_LOG
                    if (m_loggingEnabled)
                    {
                        std::cout << "RELAY Duplicated System Msg" << std::endl;
                    }
#endif
                    return;
                }
            }

            // Add to history
            m_rsmgHistory.push_back(rsmgPacketId);

            // Crop to max history
            while ((int)m_rsmgHistory.size() > MAX_RSMG_HISTORY)
            {
                m_rsmgHistory.erase(m_rsmgHistory.begin());
            }
        }

        Json::Value json;
        Json::Reader reader;
        reader.parse(jsonString, json);
        onSystemMessage(json, jsonString);
    }

    void RelayComms::onSystemMessage(const Json::Value& json, const std::string& jsonString)
    {
        auto op = json["op"].asString();
        if (op == "CONNECT")
        {
            auto netId = json["netId"].asInt();
            auto cxId = json["cxId"].asString();
            auto profileId = extractProfileIdFromCxId(cxId);
            m_netIdToCxId[netId] = cxId;
            m_cxIdToNetId[cxId] = netId;
            m_netIdToProfileId[netId] = profileId;
            m_profileIdToNetId[profileId] = netId;
            if (cxId == m_cxId)
            {
                m_netId = netId;
                m_ownerCxId = json["ownerCxId"].asString();
                m_ownerProfileId = extractProfileIdFromCxId(m_ownerCxId);
                m_lastPingTime = std::chrono::steady_clock::now();
                m_isConnected = true;
                m_resendConnectRequest = false;
                queueConnectSuccessEvent(jsonString);
            }
        }
        else if (op == "NET_ID")
        {
            auto netId = json["netId"].asInt();
            auto cxId = json["cxId"].asString();
            auto profileId = extractProfileIdFromCxId(cxId);

            Json::Value PacketIdsArray = json["orderedPacketIds"];

            // Loop through the array to get the index and value of each packet id
            for (int channelId = 0; channelId < static_cast<int>(PacketIdsArray.size()); channelId++)
            {
                int PacketId = PacketIdsArray[channelId].asInt();
                if (PacketId != 0)
                {

                    m_trackedPacketIds[channelId].insert({netId, PacketId});
                    if (m_loggingEnabled)
                    {
                        std::cout << "Added tracked packetId " << PacketId << " for netId " << netId << " at channel " << channelId << std::endl;
                    }
                }
            }

            m_netIdToCxId[netId] = cxId;
            m_cxIdToNetId[cxId] = netId;
            m_netIdToProfileId[netId] = profileId;
            m_profileIdToNetId[profileId] = netId;
        }
        else if (op == "MIGRATE_OWNER")
        {
            auto cxId = json["cxId"].asString();
            m_ownerCxId = cxId;
            m_ownerProfileId = extractProfileIdFromCxId(m_ownerCxId);
        }
        else if (op == "DISCONNECT")
        {
            auto cxId = json["cxId"].asString();
            if (m_cxId == cxId)
            {
                // We are the one that got disconnected!
                socketCleanup();
                queueErrorEvent("Relay: Disconnected by server");
                return;
            }
        }
        else if (op == "END_MATCH")
        {
            m_endMatchRequested = true;
            if (m_directMesh) m_isConnected = false;
            else socketCleanup();
        }

        queueSystemEvent(jsonString);
    }

    void RelayComms::onPONG()
    {
        m_ping = (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_lastPingTime).count();
        if (m_ping > 999)
            m_ping = 999;
#if VERBOSE_LOG
        if (m_loggingEnabled)
        {
            std::cout << "RELAY PONG: " << m_ping << std::endl;
        }
#endif
    }

    void RelayComms::onAck(const uint8_t *data)
    {
        auto ackId = *(uint64_t *)data;
        auto it = m_reliables.find(ackId);
        if (it != m_reliables.end())
        {
            auto pPacket = it->second;
#if VERBOSE_LOG
            if (m_loggingEnabled)
            {
                auto rh = (int)ntohs(*(u_short *)data);
                auto packetId = rh & 0xFFF;
                // std::cout << "Acked packet id: " << packetId << std::endl;
            }
#endif
            if (m_loggingEnabled && m_loggingPackets)
            {
                std::cout << "-*- ack recvd netId: " << m_netId << " packet: " << pPacket->id << " " << ackId << std::endl;
            }
            m_packetPool.free(pPacket);
            m_reliables.erase(it);
        }
    }

    static bool packetLE(int a, int b)
    {
        if (a > PACKET_HIGHER_THRESHOLD && b <= PACKET_LOWER_THRESHOLD)
        {
            return true;
        }
        if (b > PACKET_HIGHER_THRESHOLD && a <= PACKET_LOWER_THRESHOLD)
        {
            return false;
        }
        return a <= b;
    }

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#endif
    void RelayComms::onRelay(const uint8_t *data, int size)
    {
        auto rh = (int)ntohs(*(u_short *)data);
        auto playerMask0 = (uint64_t)ntohs(*(u_short *)(data + 2));
        auto playerMask1 = (uint64_t)ntohs(*(u_short *)(data + 4));
        auto playerMask2 = (uint64_t)ntohs(*(u_short *)(data + 6));
        auto ackId =
            (((uint64_t)rh << 48) & 0xFFFF000000000000) |
            (((uint64_t)playerMask0 << 32) & 0x0000FFFF00000000) |
            (((uint64_t)playerMask1 << 16) & 0x00000000FFFF0000) |
            (((uint64_t)playerMask2) & 0x000000000000FFFF);
        uint64_t ackIdWithoutPacketId = ackId & 0xF000FFFFFFFFFFFF;
        auto reliable = rh & RELIABLE_BIT ? true : false;
        auto ordered = rh & ORDERED_BIT ? true : false;
        auto channel = (rh >> 12) & 0x3;
        auto packetId = rh & 0xFFF;
        auto netId = (uint8_t)(playerMask2 & 0x00FF);

        if (m_loggingEnabled && m_loggingPackets)
        {
            std::cout << ">>> recv on channel: " << static_cast<int>(channel) << " from netId: " << static_cast<int>(netId) << " to netId: " << m_netId << " packet: " << packetId << " " << ackId << std::endl;
        }

        // Reconstruct ack id without packet id
        if (m_connectionType == eRelayConnectionType::UDP)
        {
            // Ack reliables, always. An ack might have been previously dropped.
            if (reliable)
            {
                sendAck(data);
            }

            if (ordered)
            {
                int prevPacketId = MAX_PACKET_ID;
                auto it = m_recvPacketId.find(ackIdWithoutPacketId);
                if (it != m_recvPacketId.end())
                {
                    prevPacketId = it->second;
                }

                // look for a tracked packetId in channel for netId
                if (m_trackedPacketIds.size() > 0)
                {
                    std::map<uint8_t, int>::iterator it;
                    it = m_trackedPacketIds[channel].find(netId);
                    if (it != m_trackedPacketIds[channel].end())
                    {
                        // use the tracked packet id rather than
                        prevPacketId = m_trackedPacketIds[channel][netId];
                        m_trackedPacketIds[channel].erase(it);
                        if (m_loggingEnabled)
                        {
                            std::cout << "Found tracked packetId for channel: "
                                      << channel << " netId: " << static_cast<int>(netId) << " which was " << prevPacketId
                                      << std::endl;
                        }
                    }
                }

                if (reliable)
                {
                    if (packetLE(packetId, prevPacketId))
                    {
                        // We already received that packet if it's lower than the last confirmed
                        // packetId. This must be a duplicate
#if VERBOSE_LOG
                        if (m_loggingEnabled)
                        {
                            std::cout << "Duplicated packet from " << (int)netId << ". got " << packetId << std::endl;
                        }
#endif
                        return;
                    }

                    // Check if it's out of order, then save it for later
                    auto &orderedReliablePackets = m_orderedReliablePackets[ackIdWithoutPacketId];
                    if (packetId != ((prevPacketId + 1) & MAX_PACKET_ID))
                    {
                        if ((int)orderedReliablePackets.size() > MAX_PACKET_ID_HISTORY)
                        {
                            socketCleanup();
                            queueErrorEvent("Relay disconnected, too many queued out of order packets.");
                            return;
                        }

                        int insertIdx = 0;
                        for (; insertIdx < (int)orderedReliablePackets.size(); ++insertIdx)
                        {
                            auto pPacket = orderedReliablePackets[insertIdx];
                            if (pPacket->id == packetId)
                            {
#if VERBOSE_LOG
                                if (m_loggingEnabled)
                                {
                                    std::cout << "Duplicated packet from " << (int)netId << ". got " << packetId << std::endl;
                                }
#endif
                                return;
                            }
                            if (packetLE(packetId, pPacket->id))
                                break;
                        }
                        auto pNewPacket = m_packetPool.alloc();
                        pNewPacket->id = packetId;
                        pNewPacket->netId = netId;
                        pNewPacket->data.assign(data + 8, data + size);
                        orderedReliablePackets.insert(orderedReliablePackets.begin() + insertIdx, pNewPacket);
#if VERBOSE_LOG
                        if (m_loggingEnabled)
                        {
                            std::cout << "Queuing out of order reliable from " << (int)netId << ". got " << packetId << std::endl;
                        }
#endif
                        return;
                    }

                    // It's in order, queue event
                    m_recvPacketId[ackIdWithoutPacketId] = packetId;
                    queueRelayEvent(netId, data + 8, size - 8);

                    // Empty previously queued packets if they follow this one
                    while (!orderedReliablePackets.empty())
                    {
                        auto pPacket = orderedReliablePackets.front();
                        if (pPacket->id == ((packetId + 1) & MAX_PACKET_ID))
                        {
                            queueRelayEvent(pPacket->netId, pPacket->data.data(), (int)pPacket->data.size());
                            orderedReliablePackets.erase(orderedReliablePackets.begin());
                            packetId = pPacket->id;
                            m_recvPacketId[ackIdWithoutPacketId] = packetId;
                            m_packetPool.free(pPacket);
                            continue;
                        }
                        break; // Out of order
                    }
                    return;
                }
                else
                {
                    if (packetLE(packetId, prevPacketId))
                    {
                        // Just drop out of order packets for unreliables
#if VERBOSE_LOG
                        if (m_loggingEnabled)
                        {
                            std::cout << "Out of order packet from " << (int)netId << ". Expecting " << ((prevPacketId + 1) & MAX_PACKET_ID) << ", got " << packetId << std::endl;
                        }
#endif
                        return;
                    }
                    m_recvPacketId[ackIdWithoutPacketId] = packetId;
                }
            }
        }

        queueRelayEvent(netId, data + 8, size - 8);
    }
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

    void RelayComms::runCallbacks()
    {
        auto now = std::chrono::steady_clock::now();

        if (m_heldDirectMesh)
        {
            m_heldDirectMesh->update(now);
            if (m_heldDirectMesh->closed()) m_heldDirectMesh.reset();
        }

        if (m_directMesh)
        {
            m_directMesh->update(now);
            if (m_directMesh->closed()) socketCleanup();
        }

        // Update socket
        if (m_pSocket)
        {
            if (m_pSocket->isConnected())
            {
                // If the socket just connected (e.g., WS background thread connected before
                // this runCallbacks tick), send the handshake CONNECT packet now.
                if (!m_isSocketConnected)
                {
                    m_isSocketConnected = true;
                    if (m_loggingEnabled)
                    {
                        std::cout << "RelayComms: Relay Socket Connected" << std::endl;
                    }
                    send(CL2RS_CONNECT, buildConnectionRequest());
                    if (m_connectionType == eRelayConnectionType::UDP)
                    {
                        m_resendConnectRequest = true;
                        m_lastConnectResendTime = now;
                    }
                }

                // Peek messages
                int packetSize;
                const uint8_t *pPacketData;
                while (m_pSocket && (pPacketData = m_pSocket->peek(packetSize)))
                {
                    onRecv(pPacketData, packetSize);
                }

                // Check for connect request resend
                if (m_connectionType == eRelayConnectionType::UDP &&
                    m_resendConnectRequest &&
                    now - m_lastConnectResendTime > std::chrono::milliseconds(CONNECT_RESEND_INTERVAL_MS))
                {
                    m_lastConnectResendTime = now;
                    send(CL2RS_CONNECT, buildConnectionRequest());
                }

                // Ping. Which also works as an heartbeat
                if (now - m_lastPingTime >= m_pingInterval &&
                    m_isConnected)
                {
                    sendPing();
                }

                // Process reliable resends
                if (m_connectionType == eRelayConnectionType::UDP)
                {
                    for (auto it = m_reliables.begin(); it != m_reliables.end(); ++it)
                    {
                        auto pPacket = it->second;
                        if (now - pPacket->timeSinceFirstSend > std::chrono::seconds(10))
                        {
                            socketCleanup();
                            queueErrorEvent("Relay disconnected, too many packet lost");
                            break;
                        }
                        if (now - pPacket->lastResendTime >= std::chrono::milliseconds((int)pPacket->resendInterval))
                        {
                            pPacket->lastResendTime = now;
                            pPacket->resendInterval = std::min<double>((double)pPacket->resendInterval * 1.25, (double)MAX_RELIABLE_RESEND_INTERVAL_MS);
                            send(pPacket->data.data(), (int)pPacket->data.size());
#if VERBOSE_LOG
                            if (m_loggingEnabled)
                            {
                                // std::cout << "Resend reliable (" << pPacket->id << ", " << std::chrono::duration_cast<std::chrono::milliseconds>(pPacket->timeSinceFirstSend - now).count() << "ms)" << std::endl;
                            }
#endif
                        }
                    }
                }

                // Check if we timeout
                if (m_connectionType == eRelayConnectionType::UDP &&
                    m_pSocket &&
                    now - m_lastRecvTime > std::chrono::seconds(TIMEOUT_SECONDS))
                {
                    socketCleanup();
                    queueErrorEvent("Relay Socket Timeout");
                }
            }
            else if (!m_pSocket->isValid())
            {
                socketCleanup();
                queueErrorEvent("Relay Socket Error: failed to connect");
            }
            else
            {
                m_pSocket->updateConnection();
                if (m_pSocket->isConnected())
                {
                    m_isSocketConnected = true;
                    if (m_loggingEnabled)
                    {
                        std::cout << "RelayComms: Relay Socket Connected" << std::endl;
                    }
                    send(CL2RS_CONNECT, buildConnectionRequest());
                    if (m_connectionType == eRelayConnectionType::UDP)
                    {
                        m_resendConnectRequest = true;
                        m_lastConnectResendTime = now;

                        std::cout << "RelayComms: Relay UDP" << std::endl;
                    }
                }
            }
        }

        updateDirectStatus(now);

        // Perform event callbacks
        {
            m_eventsCopy = m_events;
            m_events.clear();
            for (auto pEvent : m_eventsCopy)
            {
                switch (pEvent->type)
                {
                case EventType::ConnectSuccess:
                    if (m_pRelayConnectCallback)
                    {
                        m_pRelayConnectCallback->relayConnectSuccess(pEvent->message);
                    }
                    break;
                case EventType::ConnectFailure:
                    if (m_pRelayConnectCallback && !m_endMatchRequested && !m_disconnectRequested)
                    {
                        if (m_loggingEnabled)
                        {
                            std::cout << "Relay: " << pEvent->message << std::endl;
                        }
                        m_pRelayConnectCallback->relayConnectFailure(pEvent->message);
                    }
                    break;
                case EventType::DirectStatus:
                    if (!m_directStatusEnabled) break;
                    // Fall through
                case EventType::System:
                    if (m_pSystemCallback)
                    {
                        m_pSystemCallback->relaySystemCallback(pEvent->message);
                    }
                    break;
                case EventType::Relay:
                    if (m_pRelayCallback)
                    {
                        m_pRelayCallback->relayCallback(pEvent->netId, pEvent->data.data(), (int)pEvent->data.size());
                    }
                    break;
                }
                m_eventPool.free(pEvent);
            }
        }

        // Report debug info on memory (Lets only do that when connected)
#if VERBOSE_LOG
        if (m_isConnected && m_loggingEnabled)
        {
            static auto lastPoolReportingTime = now;
            if (now - lastPoolReportingTime > std::chrono::seconds(5))
            {
                lastPoolReportingTime = now;
                std::cout << "Relay Pool sizes: (Events = " << m_eventPool.size() << "," << Event::allocCount << ") (Packets = " << m_packetPool.size() << "," << Packet::allocCount << ")" << std::endl;
            }
        }
#endif
    }

    void RelayComms::queueConnectSuccessEvent(const std::string &jsonString)
    {
        auto pEvent = m_eventPool.alloc();
        pEvent->type = EventType::ConnectSuccess;
        pEvent->message = jsonString;
        m_events.push_back(pEvent);
    }

    void RelayComms::queueErrorEvent(const std::string &message)
    {
        auto pEvent = m_eventPool.alloc();
        pEvent->type = EventType::ConnectFailure;
        pEvent->message = message;
        m_events.push_back(pEvent);
    }

    void RelayComms::queueSystemEvent(const std::string &jsonString, EventType type)
    {
        auto pEvent = m_eventPool.alloc();
        pEvent->type = type;
        pEvent->message = jsonString;
        m_events.push_back(pEvent);
    }

    void RelayComms::queueRelayEvent(int netId, const uint8_t *pData, int size)
    {
        auto pEvent = m_eventPool.alloc();
        pEvent->type = EventType::Relay;
        pEvent->netId = netId;
        if (size > 0) pEvent->data.assign(pData, pData + size);
        else pEvent->data.clear();
        m_events.push_back(pEvent);
    }
};
