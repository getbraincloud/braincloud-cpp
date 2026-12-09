// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "braincloud/BrainCloudRelay.h"
#include "braincloud/BrainCloudClient.h"
#include "braincloud/IRelayConnectCallback.h"

#include <cstdlib>

#include "braincloud/internal/RelayComms.h"

namespace BrainCloud
{
	BrainCloudRelay::BrainCloudRelay(RelayComms* commsLayer, BrainCloudClient* client)
		: m_commsLayer(commsLayer)
        , m_client(client)
	{
	}

    void BrainCloudRelay::connect(eRelayConnectionType connectionType, const std::string& host, int port, const std::string& passcode, const std::string& lobbyId, IRelayConnectCallback* callback)
    {
        m_commsLayer->connect(connectionType, host, port, passcode, lobbyId, callback);
    }

    namespace
    {
        std::string field(const Json::Value& object, const char* key)
        {
            return object[key].isString() ? object[key].asString() : std::string();
        }

        int relayPort(const Json::Value& ports, const char* key)
        {
            if (!ports.isObject()) return 0;
            const auto& value = ports[key];
            long number = 0;
            if (value.isInt())
                number = value.asInt();
            else if (value.isString())
            {
                const auto text = value.asString();
                char* end = nullptr;
                number = std::strtol(text.c_str(), &end, 10);
                if (end == text.c_str() || *end) return 0;
            }
            return number > 0 && number <= 65535 ? static_cast<int>(number) : 0;
        }

        std::string resolveRoomReady(eRelayConnectionType preferred, bool ssl, const Json::Value& event,
                                     eRelayConnectionType& type, RelayConnectOptions& options)
        {
            if (!event.isObject()) return "expected a ROOM_READY JSON object";
            const auto operation = field(event, "operation");
            if (!operation.empty() && operation != "ROOM_READY") return "expected a ROOM_READY event";
            const auto& data = event["data"].isObject() ? event["data"] : event;
            const auto& connect = data["connectData"];
            if (!connect.isObject()) return "the event has no connectData";

            options.lobbyId = field(data, "lobbyId");
            if (options.lobbyId.empty()) return "the event has no lobbyId";
            if (field(connect, "type") == "direct")
            {
                type = eRelayConnectionType::DIRECT;
                return {};
            }

            const bool wantsWss = preferred == eRelayConnectionType::WSS ||
                                  (preferred == eRelayConnectionType::WS && ssl);
            const auto& ports = connect["ports"];
            options.host = field(connect, "address");
            const auto secureUrl = field(connect, "secureUrl");
            if ((options.host.empty() || !ports.isObject()) && (!wantsWss || secureUrl.empty()))
                return "connectData has no address or ports";

            const int gamelift = relayPort(ports, "gamelift");
            const int singlePort = gamelift ? gamelift : relayPort(ports, "i3d");
            if (singlePort)
            {
                if (ssl || wantsWss) return "the server offers no secure WebSocket";
                type = eRelayConnectionType::WS;
                options.port = singlePort;
            }
            else if (wantsWss)
            {
                if (secureUrl.compare(0, 6, "wss://") != 0 || secureUrl.size() == 6)
                    return "the server offers no secure WebSocket";
                type = eRelayConnectionType::WSS;
                options.host = secureUrl;
                options.ssl = true;
            }
            else
            {
                const char* key = nullptr;
                switch (preferred)
                {
                    case eRelayConnectionType::UDP: key = "udp"; break;
                    case eRelayConnectionType::TCP: key = "tcp"; break;
                    case eRelayConnectionType::WS: key = "ws"; break;
                    default: return "preferred connection type must be WS, WSS, TCP or UDP";
                }
                options.port = relayPort(ports, key);
                if (!options.port) return std::string("the server offers no ") + key + " port";
            }
            options.passcode = field(data, "passcode");
            if (options.passcode.empty()) return "the event has no passcode";
            return {};
        }
    }

    bool BrainCloudRelay::tryGetConnectOptionsFromRoomReady(eRelayConnectionType preferredType, bool useSsl,
        const std::string& roomReadyJson, eRelayConnectionType& connectionType,
        RelayConnectOptions& options, std::string& error) const
    {
        Json::Value event;
        Json::Reader reader;
        connectionType = preferredType;
        options = {};
        if (!reader.parse(roomReadyJson, event)) event = Json::Value();
        error = resolveRoomReady(preferredType, useSsl, event, connectionType, options);
        return error.empty();
    }

    void BrainCloudRelay::connectFromRoomReady(eRelayConnectionType preferredType, bool useSsl,
        const std::string& roomReadyJson, IRelayConnectCallback* callback)
    {
        eRelayConnectionType type;
        RelayConnectOptions options;
        std::string error;
        if (tryGetConnectOptionsFromRoomReady(preferredType, useSsl, roomReadyJson, type, options, error))
            connect(type, options.host, options.port, options.passcode, options.lobbyId, callback);
        else if (callback)
        {
            Json::Value reply;
            reply["status"] = 403;
            reply["reason_code"] = 90300; // RS_CLIENT_ERROR
            reply["status_message"] = "Relay: cannot connect from ROOM_READY: " + error;
            reply["severity"] = "ERROR";
            callback->relayConnectFailure(Json::FastWriter().write(reply));
        }
    }

    bool BrainCloudRelay::resumeDirect()
    {
        return m_commsLayer->resumeDirect();
    }

    void BrainCloudRelay::enableDirectStatus(bool enable)
    {
        m_commsLayer->enableDirectStatus(enable);
    }

    bool BrainCloudRelay::isDirectStatusEnabled() const
    {
        return m_commsLayer->isDirectStatusEnabled();
    }

    bool BrainCloudRelay::isDirect() const
    {
        return isConnected() && getConnectionType() == eRelayConnectionType::DIRECT;
    }

    eRelayConnectionType BrainCloudRelay::getConnectionType() const
    {
        return m_commsLayer->getConnectionType();
    }

    void BrainCloudRelay::disconnect()
    {
        m_commsLayer->disconnect();
    }

    void BrainCloudRelay::enableDirectConnect(bool enable)
    {
        m_client->getRTTComms()->enableDirectConnect(enable);
    }

    bool BrainCloudRelay::isDirectConnectEnabled() const
    {
        return m_client->getRTTComms()->isDirectConnectEnabled();
    }

    void BrainCloudRelay::setDirectConnectLocalAddresses(bool include)
    {
        m_client->getRTTComms()->setDirectConnectLocalAddresses(include);
    }

    bool BrainCloudRelay::getDirectConnectLocalAddresses() const
    {
        return m_client->getRTTComms()->getDirectConnectLocalAddresses();
    }

    void BrainCloudRelay::endMatch(const std::string& jsonPayload)
    {
        m_commsLayer->endMatch(JsonUtil::jsonStringToValue(jsonPayload));
    }

    bool BrainCloudRelay::isConnected() const
    {
        return m_commsLayer->isConnected();
    }

    int BrainCloudRelay::getPing() const
    {
        return m_commsLayer->getPing();
    }

    void BrainCloudRelay::setPingInterval(int intervalSeconds)
    {
        m_commsLayer->setPingInterval(intervalSeconds);
    }

    const std::string& BrainCloudRelay::getOwnerProfileId() const
    {
        return m_commsLayer->getOwnerProfileId();
    }

    const std::string& BrainCloudRelay::getOwnerCxId() const
    {
        return m_commsLayer->getOwnerCxId();
    }

    const std::string& BrainCloudRelay::getProfileIdForNetId(int netId) const
    {
        return m_commsLayer->getProfileIdForNetId(netId);
    }

    int BrainCloudRelay::getNetIdForProfileId(const std::string& profileId) const
    {
        return m_commsLayer->getNetIdForProfileId(profileId);
    }

    const std::string& BrainCloudRelay::getCxIdForNetId(int netId) const
    {
        return m_commsLayer->getCxIdForNetId(netId);
    }

    int BrainCloudRelay::getNetIdForCxId(const std::string& cxId) const
    {
        return m_commsLayer->getNetIdForCxId(cxId);
    }

    void BrainCloudRelay::registerRelayCallback(IRelayCallback* callback)
    {
        m_commsLayer->registerRelayCallback(callback);
    }

    void BrainCloudRelay::deregisterRelayCallback()
    {
        m_commsLayer->deregisterRelayCallback();
    }

    void BrainCloudRelay::registerSystemCallback(IRelaySystemCallback* callback)
    {
        m_commsLayer->registerSystemCallback(callback);
    }

    void BrainCloudRelay::deregisterSystemCallback()
    {
        m_commsLayer->deregisterSystemCallback();
    }

    void BrainCloudRelay::send(const uint8_t* data, int size, uint64_t toNetId, bool reliable, bool ordered, eRelayChannel channel)
    {
        if (toNetId == TO_ALL_PLAYERS)
        {
            sendToAll(data, size, reliable, ordered, channel);
        }
        else if (toNetId < 40)
        {
            uint64_t playerMask = uint64_t(1) << toNetId;
            m_commsLayer->send(data, size, playerMask, reliable, ordered, channel);
        }
    }

    void BrainCloudRelay::sendToPlayers(const uint8_t* data, int size, uint64_t playerMask, bool reliable, bool ordered, eRelayChannel channel)
    {
        m_commsLayer->send(data, size, playerMask, reliable, ordered, channel);
    }

    void BrainCloudRelay::sendToAll(const uint8_t* data, int size, bool reliable, bool ordered, eRelayChannel channel)
    {
        const auto& myProfileId = m_client->getAuthenticationService()->getProfileId();
        auto myNetId = m_commsLayer->getNetIdForProfileId(myProfileId);

        const uint64_t myBit = myNetId >= 0 && myNetId < 40 ? uint64_t(1) << myNetId : 0;
        uint64_t myInvertedBits = ~myBit;
        uint64_t playerMask = TO_ALL_PLAYERS & myInvertedBits;
        m_commsLayer->send(data, size, playerMask, reliable, ordered, channel);
    }
};
