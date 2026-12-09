// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/RTTComms.h"

#include "braincloud/BrainCloudClient.h"
#include "braincloud/IRTTCallback.h"
#include "braincloud/IRTTConnectCallback.h"
#include "braincloud/internal/ITCPSocket.h"
#include "braincloud/internal/DirectConnector.h"
#if (!defined(TARGET_OS_WATCH) || TARGET_OS_WATCH == 0)
#include "braincloud/internal/IWebSocket.h"
#endif
#include "braincloud/internal/TimeUtil.h"

#include <iostream>
#include <thread>
#include <sstream>

namespace BrainCloud
{
    namespace
    {
        constexpr bool DEFAULT_DIRECT_LOCAL_ADDRESSES =
#if defined(TARGET_OS_IOS) && TARGET_OS_IOS
            false;
#else
            true;
#endif
    }

    // The request holds a callback for this particular probe. Late answers can update
    // only their original status, which RTT drops at opt-out or disconnect.
    struct RTTComms::NatStatus : IServerCallback
    {
        std::atomic<const char*> state{"Testing"};
        StunClient::Report report;
        bool reported = false;

        void serverCallback(ServiceName, ServiceOperation, const std::string&) override
        {
            state = "Accepted";
        }

        void serverError(ServiceName, ServiceOperation, int, int, const std::string&) override
        {
            state = "Failed";
        }
    };

    RTTComms::RTTCallback::RTTCallback(RTTCallbackType type)
        : _type(type)
    {
    }

    RTTComms::RTTCallback::RTTCallback(RTTCallbackType type, const std::string& message)
        : _type(type)
        , _message(message)
    {
    }

    RTTComms::RTTCallback::RTTCallback(RTTCallbackType type, const Json::Value& json)
        : _type(type)
        , _json(json)
    {
    }

    RTTComms::RTTCallback::RTTCallback(RTTCallbackType type, const Json::Value& json, const std::string& message)
        : _type(type)
        , _message(message)
        , _json(json)
    {
    }

    RTTComms::RTTComms(BrainCloudClient* client)
        : _directIncludeLocalAddresses(DEFAULT_DIRECT_LOCAL_ADDRESSES)
        , _directConnector(new DirectConnector([this](const ServiceOperation& operation, const Json::Value& data) {
            if (_directRttConnected && _client->isAuthenticated())
                _client->sendRequest(new ServerCall(ServiceName::Lobby, operation, data, this));
        }))
        , _isInitialized(false)
        , _client(client)
        , _loggingEnabled(false)
        , _connectCallback(NULL)
        , _socket(NULL)
        , _rttConnectionStatus(BrainCloudRTT::RTTConnectionStatus::Disconnected)
        , _receivingRunning(false)
        , _heartbeatRunning(false)
        , _useWebSocket(true)
        , _heartbeatSeconds(30)
        , _lastHeartbeatTime(0)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::RTTComms" << std::endl;
#endif
    }

    RTTComms::~RTTComms()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::~RTTComms" << std::endl;
#endif
        shutdown();
    }

    void RTTComms::initialize()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::initialize" << std::endl;
#endif
        enableDirectConnect(false);
        _directIncludeLocalAddresses = DEFAULT_DIRECT_LOCAL_ADDRESSES;
        _isInitialized = true;
    }

    bool RTTComms::isInitialized() const
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::isInitialized" << std::endl;
#endif
        return _isInitialized;
    }

    void RTTComms::shutdown()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::shutdown" << std::endl;
#endif
        resetCommunication();
        _directConnectEnabled = false;
        _isInitialized = false;
    }

    void RTTComms::resetCommunication()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::resetCommunication" << std::endl;
#endif
        _directRttConnected = false;
        cancelDirectProbe();
        _stun = {};
        _directConnector->disconnect();
        if (isRTTEnabled())
        {
            _rttConnectionStatus = BrainCloudRTT::RTTConnectionStatus::Disconnecting;
            closeSocket();
            _directRttConnected = false;
            _eventQueueMutex.lock();
            _callbackEventQueue.clear();
            _eventQueueMutex.unlock();
            _rttConnectionStatus = BrainCloudRTT::RTTConnectionStatus::Disconnected;
        }
    }

    void RTTComms::closeSocket()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::closeSocket" << std::endl;
#endif
        std::unique_lock<std::mutex> lock(_socketMutex);

        if (_socket)
        {
            _socket->close();

            // We wait for the recv/send threads to shutdown
            _heartBeatMutex.lock();
            _heartbeatCondition.notify_one();
            _heartBeatMutex.unlock();
            if (_receivingRunning || _heartbeatRunning)
            {
                _threadsCondition.wait(lock, [this]()
                {
                    return !(_receivingRunning || _heartbeatRunning);
                });
            }

            delete _socket;
            _socket = NULL;
            if (_disconnectedWithReason == true)
            {
                Json::FastWriter myWriter;
                std::string output ="\n" + myWriter.write(_msg); 
                printf("%s",output.c_str());
            } 
        }
    }

    void RTTComms::enableRTT(IRTTConnectCallback* callback, bool useWebSocket)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::enableRTT" << std::endl;
#endif
        if(isRTTEnabled() || _rttConnectionStatus == BrainCloudRTT::RTTConnectionStatus::Connecting)
        {
            return;
        }
        else if(!_client->isAuthenticated() || _client->isKillswitchEngaged())
        {
#if RTTCOMMS_LOG_EVERY_METHODS
            std::cout << "VERBOSE: RTT: EnableRTT called before calling authentication request. Disabling RTT." << std::endl;
#endif
            callback->rttConnectFailure("RTT: EnableRTT called before calling authentication request. Disabling RTT.");
        }
        else 
        {               
            _connectCallback = callback;
            _useWebSocket = useWebSocket;

            _appId = _client->getAppId();
            _sessionId = _client->getSessionId();
            _profileId = _client->getAuthenticationService()->getProfileId();

            _client->getRTTService()->requestClientConnection(this);
        }
    }

    void RTTComms::disableRTT()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::disableRTT" << std::endl;
#endif
        if(!isRTTEnabled() || _rttConnectionStatus == BrainCloudRTT::RTTConnectionStatus::Disconnecting)
        {
            return;
        }
        else
        {     
            resetCommunication();   
        }
    }

    bool RTTComms::isRTTEnabled()
    {
        return _rttConnectionStatus == BrainCloudRTT::RTTConnectionStatus::Connected;
    }

    BrainCloudRTT::RTTConnectionStatus RTTComms::getConnectionStatus()
    {
        return _rttConnectionStatus;
    }

    bool RTTComms::getLoggingEnabled()
    {
        return _loggingEnabled;
    }

    void RTTComms::enableLogging(bool isEnabled)
    {
        _loggingEnabled = isEnabled;
    }

    const std::string& RTTComms::getConnectionId()
    {
        return _connectionId;
    }

    void RTTComms::enableDirectConnect(bool enable)
    {
        enable = enable && StunClient::supportsUdp();
        if (enable == _directConnectEnabled) return;
        _directConnectEnabled = enable;
        if (enable)
        {
            startDirectProbe();
            return;
        }

        const bool withdraw = _natReported && _directRttConnected && _client->isAuthenticated();
        cancelDirectProbe();
        if (withdraw) sendNatReport(StunClient::Report{});
    }

    bool RTTComms::isDirectConnectEnabled() const
    {
        return _directConnectEnabled;
    }

    void RTTComms::setDirectConnectLocalAddresses(bool include)
    {
        _directIncludeLocalAddresses = include;
    }

    bool RTTComms::getDirectConnectLocalAddresses() const
    {
        return _directIncludeLocalAddresses;
    }

    std::unique_ptr<DirectConnection> RTTComms::takeDirectConnection(const std::string& lobbyId)
    {
        return _directConnector->takeConnection(lobbyId);
    }

    DirectStatus RTTComms::getDirectAttemptStatus(std::chrono::steady_clock::time_point now) const
    {
        return _directConnector->status(now);
    }

    void RTTComms::fillDirectNetworkStatus(Json::Value& status) const
    {
        status["enabled"] = _directConnectEnabled;
        status["networkTest"] = _natStatus ? _natStatus->state.load() : "None";
        const bool reported = _natStatus && _natStatus->reported;
        status["udp"] = reported && _natStatus->report.udp;
        if (reported) status["natMapping"] = _natStatus->report.mapping;
    }

    void RTTComms::startDirectProbe()
    {
        if (_directConnectEnabled && _directRttConnected && !_directProbe && !_natReported &&
            !_stun.host.empty() && _client->isAuthenticated())
        {
            _natStatus = std::make_shared<NatStatus>();
            _directProbe = StunClient::Probe::start(_stun);
        }
    }

    void RTTComms::cancelDirectProbe()
    {
        if (_directProbe) _directProbe->cancelled = true;
        _directProbe.reset();
        _natStatus.reset();
        _natReported = false;
    }

    void RTTComms::updateDirectProbe()
    {
        if (!_directRttConnected || !_client->isAuthenticated())
        {
            cancelDirectProbe();
            return;
        }

        if (_directProbe && _directProbe->finished)
        {
            const auto report = _directProbe->report;
            _directProbe.reset();
            _natReported = true;
            sendNatReport(report);
        }
    }

    void RTTComms::sendNatReport(const StunClient::Report& report)
    {
        Json::Value data(Json::objectValue);
        data["natInfo"] = report.toNatInfo();
        auto* request = new ServerCall(ServiceName::RTTRegistration, ServiceOperation::SetNatInfo,
                                       data, this);
        if (_natStatus)
        {
            _natStatus->state = "Sent";
            _natStatus->report = report;
            _natStatus->reported = true;
            request->setOwnedCallback(_natStatus);
        }
        _client->sendRequest(request);
    }

    void RTTComms::runCallbacks()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        // removing this from logging every method BECAUSE it prints out too often and wipes out other useful logs
        // keeping in code though since we may want to print this sometimes
        // std::cout << "VERBOSE: RTTComms::runCallbacks" << std::endl;
#endif
        _eventQueueMutex.lock();
        auto eventsCopy = _callbackEventQueue;
        _callbackEventQueue.clear();
        _eventQueueMutex.unlock();

        for (int i = 0; i < (int)eventsCopy.size(); ++i)
        {
            RTTCallback& callback = eventsCopy[i];
            switch (callback._type)
            {
                case RTTCallbackType::ConnectSuccess:
                {
                    startDirectProbe();
                    if (_connectCallback)
                    {
                        _connectCallback->rttConnectSuccess();
                    }
                    break;
                }
                case RTTCallbackType::ConnectFailure:
                {
                    if (_connectCallback)
                    {
                        _connectCallback->rttConnectFailure(callback._message);
                    }
                    break;
                }
                case RTTCallbackType::Event:
                {
                    const bool privateEvent = DirectConnector::isPrivateEvent(callback._json);
                    if (_directConnector->filterEvent(callback._json, _directConnectEnabled,
                                                      _stun, _directIncludeLocalAddresses))
                        break;
                    if (privateEvent)
                        callback._message = Json::FastWriter().write(callback._json);
                    std::string serviceName = callback._json["service"].asString();
                    std::map<std::string, IRTTCallback*>::iterator it = _callbacks.find(serviceName);
                    if (it != _callbacks.end())
                    {
                        it->second->rttCallback(callback._message);
                    }
                    break;
                }
            }
        }
        updateDirectProbe();
        if (_directRttConnected && _client->isAuthenticated())
            _directConnector->update(_directConnectEnabled);
        else
            _directConnector->disconnect();
    }

    void RTTComms::registerRTTCallback(const ServiceName& serviceName, IRTTCallback* callback)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::registerRTTCallback" << std::endl;
#endif
        _callbacks[serviceName.getValue()] = callback;
    }

    void RTTComms::deregisterRTTCallback(const ServiceName& serviceName)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::deregisterRTTCallback" << std::endl;
#endif
        std::map<std::string, IRTTCallback*>::iterator it = _callbacks.find(serviceName.getValue());
        if (it != _callbacks.end())
        {
            _callbacks.erase(it);
        }
    }

    void RTTComms::deregisterAllRTTCallbacks()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::deregisterAllRTTCallbacks" << std::endl;
#endif
        _callbacks.clear();
    }

    // IServerCallback
    void RTTComms::serverCallback(ServiceName serviceName, ServiceOperation serviceOperation, const std::string& jsonData)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::serverCallback()" << serviceName.getValue() << ", " << serviceOperation.getValue() << ", " << jsonData << std::endl;
#endif
        if (serviceName == ServiceName::RTTRegistration && serviceOperation == ServiceOperation::RequestClientConnection)
        {
            Json::Reader reader;
            Json::Value json;
            reader.parse(jsonData, json);
            processRTTMessage(serviceOperation, json);
        }
    }

    void RTTComms::serverError(ServiceName serviceName, ServiceOperation serviceOperation, int statusCode, int reasonCode, const std::string& jsonError)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::serverError()" << serviceName.getValue() << ", " << serviceOperation.getValue() << ", " << statusCode << ", " << reasonCode << ", " << jsonError << std::endl;
#endif
        if (serviceOperation == ServiceOperation::SendDirectConnectCandidates ||
            serviceOperation == ServiceOperation::DirectConnectResult)
        {
            if (_loggingEnabled)
                std::cout << "Direct Connect " << serviceOperation.getValue() << " failed: "
                          << statusCode << " " << reasonCode << std::endl;
            return;
        }
        if (serviceOperation == ServiceOperation::SetNatInfo)
        {
            if (_loggingEnabled)
                std::cout << "Direct Connect NAT report rejected: " << statusCode << " " << reasonCode << std::endl;
            return;
        }
        if (_connectCallback)
        {
            _connectCallback->rttConnectFailure(jsonError);
        }
    }

    void RTTComms::processRTTMessage(const ServiceOperation& serviceOperation, const Json::Value& jsonData)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::processRTTMessage" << std::endl;
#endif
        if (serviceOperation == ServiceOperation::RequestClientConnection)
        {
            const Json::Value& data = jsonData["data"];
            _directRttConnected = false;
            cancelDirectProbe();
            _directConnector->disconnect();
            _stun = StunClient::readConfiguration(data["stun"]);
            _endpoint = getEndpointToUse(data["endpoints"]);
            if (_endpoint.isNull())
            {
                if (_connectCallback)
                {
                    _connectCallback->rttConnectFailure("No endpoint available");
                    return;
                }
            }

            _auth = data["auth"];
            connect();
        }
    }

    Json::Value RTTComms::getEndpointToUse(const Json::Value& endpoints) const
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::getEndpointToUse" << std::endl;
#endif
        if (_useWebSocket)
        {
            //   1st choice: websocket + ssl
            //   2nd: websocket
            Json::Value endpoint = getEndpointForType(endpoints, "ws", true);
            if (!endpoint.isNull())
            {
                return endpoint;
            }
            return getEndpointForType(endpoints, "ws", false);
        }
        else
        {
            //   1st choice: tcp
            //   2nd: tcp + ssl (not implemented yet)
            Json::Value endpoint = getEndpointForType(endpoints, "tcp", false);
            if (!endpoint.isNull())
            {
                return endpoint;
            }
            return getEndpointForType(endpoints, "tcp", true);
        }
    }

    Json::Value RTTComms::getEndpointForType(const Json::Value& endpoints, const std::string& type, bool wantSsl)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::getEndpointForType" << std::endl;
#endif
        for (int i = 0; i < (int)endpoints.size(); ++i)
        {
            const Json::Value& endpoint = endpoints[i];
            const std::string protocol = endpoint["protocol"].asString();
            if (protocol == type)
            {
                if (wantSsl)
                {
                    if (endpoint["ssl"].asBool())
                    {
                        return endpoint;
                    }
                }
                else
                {
                    return endpoint;
                }
            }
        }

        return Json::nullValue;
    }

    void RTTComms::connect()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::connect" << std::endl;
#endif
        _rttConnectionStatus = BrainCloudRTT::RTTConnectionStatus::Connecting;
#if (!defined(TARGET_OS_WATCH) || TARGET_OS_WATCH == 0)
        _disconnectedWithReason = false;
        std::thread connectionThread([this]
        {
            std::string host = _endpoint["host"].asString();
            int port = _endpoint["port"].asInt();

            std::map<std::string, std::string> headers;
            std::vector<std::string> keys = _auth.getMemberNames();
            for (int i = 0; i < (int)keys.size(); ++i)
            {
                headers[keys[i]] = _auth[keys[i]].asString();
            }

            {
                {
                    std::unique_lock<std::mutex> lock(_socketMutex);
                    if (_useWebSocket)
                    {
                        if (_endpoint["ssl"].asBool())
                        {
                            host = "wss://" + host;
                        }
                        else
                        {
                            host = "ws://" + host;
                        }
                        
                        // Add headers to the query URL
                        if (!headers.empty())
                        {
                            host += "?";
                            for (std::map<std::string, std::string>::iterator it = headers.begin(); it != headers.end(); ++it)
                            {
                                const std::string& key = it->first;
                                const std::string& value = it->second;

                                if (host.back() != '?')
                                {
                                    host += "&";
                                }
                                host += key + "=" + value;
                            }
                        }
                        #ifndef LIBWEBSOCKETS_OFF
                        // only creates this object if the required files are linked in
                        // could arise if libwebsockets are OFF in the makefile but ON in the app
                        // in this case, there WILL be a connection error called after enableRTT()
                        _socket = IWebSocket::create(host, port, headers);
                        #endif
                    }
                    else
                    {
                        _socket = ITCPSocket::create(host, port);
                    }
                }
                if (!_socket || !_socket->isValid())
                {
                    closeSocket();
                    failedToConnect();
                    _rttConnectionStatus = BrainCloudRTT::RTTConnectionStatus::Disconnected;
                    return;
                }

                _rttConnectionStatus = BrainCloudRTT::RTTConnectionStatus::Connected;
            }

            _lastHeartbeatTime = TimeUtil::getMonotonicTimeMillis();

            if (_loggingEnabled)
            {
                std::cout << "RTT: connected" << std::endl;
            }

            onSocketConnected();
        });
        connectionThread.detach();
#else
        failedToConnect();
#endif
    }

    void RTTComms::failedToConnect()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::failedToConnect" << std::endl;
#endif
        std::string host;
        int port = 0;

        if (!_endpoint.isNull())
        {
            host = _endpoint["host"].asString();
            port = _endpoint["port"].asInt();
        }

        _eventQueueMutex.lock();
        _callbackEventQueue.push_back(RTTCallback(RTTCallbackType::ConnectFailure, "Failed to connect to RTT Event server: " + host + ":" + std::to_string(port)));
        _eventQueueMutex.unlock();
    }

    Json::Value RTTComms::buildConnectionRequest(const std::string& protocol)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::buildConnectionRequest" << std::endl;
#endif
        Json::Value json;
        json["operation"] = "CONNECT";
        json["service"] = "rtt";
        
        Json::Value system;
        system["protocol"] = protocol;
        system["platform"] = "C++";
        
        Json::Value jsonData;
        jsonData["appId"] = _appId;
        jsonData["profileId"] = _profileId;
        jsonData["sessionId"] = _sessionId;
        jsonData["auth"] = _auth;
        jsonData["system"] = system;
        json["data"] = jsonData;

        return json;
    }

    void RTTComms::onSocketConnected()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::onSocketConnected" << std::endl;
#endif
        startReceiving();

        if (!send(buildConnectionRequest(_useWebSocket ? "ws" : "tcp")))
        {
            failedToConnect();
        }
    }

    bool RTTComms::send(const Json::Value& jsonData)
    {
        if (_loggingEnabled)
        {
            Json::StyledWriter writer;
            std::string message = writer.write(jsonData);
            std::cout << "RTT SEND " << message << std::endl;
        }

        std::unique_lock<std::mutex> lock(_socketMutex);
        if (isRTTEnabled())
        {
            Json::FastWriter writer;
            std::string message = writer.write(jsonData);
            _socket->send(message);
        }

        return true;
    }

    void RTTComms::startReceiving()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::startReceiving" << std::endl;
#endif
        _receivingRunning = true;
        std::thread receiveThread([this]
        {
            while (isRTTEnabled())
            {
                std::string message = _socket->recv();
                if (message.empty())
                {
                    break;
                }
                onRecv(message);
            }

            std::unique_lock<std::mutex> lock(_socketMutex);
            _directRttConnected = false;
            _receivingRunning = false;
            _threadsCondition.notify_one();
        });
        receiveThread.detach();
    }

    void RTTComms::startHeartbeat()
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::startHeartbeat" << std::endl;
#endif
        _heartbeatRunning = true;
        std::thread heartbeatThread([this]
        {
            Json::Value jsonHeartbeat;
            jsonHeartbeat["operation"] = "HEARTBEAT";
            jsonHeartbeat["service"] = "rtt";

            std::unique_lock<std::mutex> lock(_heartBeatMutex);

            while (isRTTEnabled())
            {
                int64_t sleepTime = ((int64_t)_heartbeatSeconds * 1000) - (TimeUtil::getMonotonicTimeMillis() - _lastHeartbeatTime);
                if (sleepTime > 0)
                {
                    _heartbeatCondition.wait_for(lock, std::chrono::milliseconds(sleepTime));
                }
                else
                {
                    send(jsonHeartbeat);
                    _lastHeartbeatTime = TimeUtil::getMonotonicTimeMillis();
                }
            }

            _heartbeatRunning = false;
            _threadsCondition.notify_one();
        });
        heartbeatThread.detach();
    }

    void RTTComms::onRecv(const std::string& message)
    {
        Json::Reader reader;
        Json::Value jsonData;
        if (!reader.parse(message, jsonData))
        {
            failedToConnect();
            return;
        }

        if (_loggingEnabled)
        {
            const bool privateEvent = DirectConnector::isPrivateEvent(jsonData);
            std::cout << "RTT RECV: "
                      << (privateEvent ? jsonData["operation"].asString() : message) << std::endl;
        }
        processRttMessage(jsonData, message);
    }

    void RTTComms::processRttMessage(const Json::Value& json, const std::string& message)
    {
#if RTTCOMMS_LOG_EVERY_METHODS
        std::cout << "VERBOSE: RTTComms::processRttMessage("
                  << (DirectConnector::isPrivateEvent(json) ? json["operation"].asString() : message)
                  << std::endl;
#endif
        std::string serviceName = json["service"].asString();
        std::string operation = json["operation"].asString();
        if (serviceName == "rtt")
        {
            if (operation == "CONNECT")
            {
                _heartbeatSeconds = json["data"].get("heartbeatSeconds", 30).asInt();
                _connectionId = json["data"]["cxId"].asString();

                startHeartbeat();

                _eventQueueMutex.lock();
                _directRttConnected = true;
                _callbackEventQueue.push_back(RTTCallback(RTTCallbackType::ConnectSuccess));
                _eventQueueMutex.unlock();
            }
            else if (operation == "DISCONNECT")
            {
                _directRttConnected = false;
                _disconnectedWithReason = true;
                _disconnectReasonMessage = json["data"]["reason"].asString();
                _disconnectReasonCode = json["data"]["reasonCode"].asInt();

			    _msg["reasonCode"] = _disconnectReasonCode;
			    _msg["reason"] = _disconnectReasonMessage;
            }
        }
        else
        {
            _eventQueueMutex.lock();
            _callbackEventQueue.push_back(RTTCallback(RTTCallbackType::Event, json, message));
            _eventQueueMutex.unlock();
        }
    }
};
