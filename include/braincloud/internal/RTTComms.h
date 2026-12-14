#pragma once

#if __APPLE__
    // for deployment TARGET_OS definitions
    #include "TargetConditionals.h"
#endif

#include "braincloud/IServerCallback.h"
#include "braincloud/ServiceName.h"
#include "braincloud/BrainCloudRTT.h"
#include "braincloud/internal/StunClient.h"
#include "braincloud/internal/DirectStatus.h"

#include "json/json.h"

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <condition_variable>
#include <chrono>

namespace BrainCloud
{
    class BrainCloudClient;
    class DirectConnector;
    struct DirectConnection;
    class BrainCloudWSSocket;
    class IRTTConnectCallback;
    class IRTTCallback;
    class ISocket;
#if (!defined(TARGET_OS_WATCH) || TARGET_OS_WATCH == 0)
    class IWebSocket;
#endif

    class RTTComms : public IServerCallback
    {
    public:
        RTTComms(BrainCloudClient* client);
        virtual ~RTTComms();

        void initialize();
        bool isInitialized() const;
        void shutdown();
        void resetCommunication();

        void enableRTT(IRTTConnectCallback* callback, bool useWebSocket);
        void disableRTT();
        bool isRTTEnabled();
        bool getLoggingEnabled();
        BrainCloudRTT::RTTConnectionStatus getConnectionStatus();
        void enableLogging(bool isEnabled);
        const std::string& getConnectionId();

        void enableDirectConnect(bool enable);
        bool isDirectConnectEnabled() const;
        void setDirectConnectLocalAddresses(bool include);
        bool getDirectConnectLocalAddresses() const;
        std::unique_ptr<DirectConnection> takeDirectConnection(const std::string& lobbyId);

        DirectStatus getDirectAttemptStatus(std::chrono::steady_clock::time_point now) const;
        void fillDirectNetworkStatus(Json::Value& status) const;

        void runCallbacks();
        void registerRTTCallback(const ServiceName& serviceName, IRTTCallback* callback);
        void deregisterRTTCallback(const ServiceName& serviceName);
        void deregisterAllRTTCallbacks();

    private:
        enum RTTCallbackType
        {
            ConnectSuccess,
            ConnectFailure,
            Event
        };

        class RTTCallback
        {
        public:
            RTTCallbackType _type;
            std::string _message;
            Json::Value _json;

            RTTCallback(RTTCallbackType type);
            RTTCallback(RTTCallbackType type, const std::string& message);
            RTTCallback(RTTCallbackType type, const Json::Value& json);
            RTTCallback(RTTCallbackType type, const Json::Value& json, const std::string& message);
        };

        // IServerCallback
        void serverCallback(ServiceName serviceName, ServiceOperation serviceOperation, const std::string& jsonData);
        void serverError(ServiceName serviceName, ServiceOperation serviceOperation, int statusCode, int reasonCode, const std::string& jsonError);

        void processRTTMessage(const ServiceOperation& serviceOperation, const Json::Value& jsonData);
        Json::Value getEndpointToUse(const Json::Value& endpoints) const;
        static Json::Value getEndpointForType(const Json::Value& endpoints, const std::string& type, bool wantSsl);

        void closeSocket();

        void connect();
        void failedToConnect();
        void onSocketConnected();
        void startReceiving();
        void startHeartbeat();
        Json::Value buildConnectionRequest(const std::string& protocol);
        bool send(const Json::Value& jsonData);
        void onRecv(const std::string& message);
        void processRttMessage(const Json::Value& json, const std::string& message);

        void startDirectProbe();
        void cancelDirectProbe();
        void updateDirectProbe();
        void sendNatReport(const StunClient::Report& report);

        // Only the RTT socket thread sets the acknowledgement flag. The callback thread owns
        // the settings and selects which probe result belongs to the current connection.
        std::atomic<bool> _directRttConnected{false};
        bool _directConnectEnabled = false;
        bool _directIncludeLocalAddresses;
        bool _natReported = false;
        StunClient::Configuration _stun;
        struct NatStatus;
        std::shared_ptr<NatStatus> _natStatus;
        std::shared_ptr<StunClient::Probe> _directProbe;
        std::unique_ptr<DirectConnector> _directConnector;

        bool _isInitialized;

        BrainCloudClient* _client;
        bool _loggingEnabled;
        IRTTConnectCallback* _connectCallback;

        std::string _appId;
        std::string _sessionId;
        std::string _profileId;
        std::string _connectionId;
        std::string _disconnectReasonMessage;

        Json::Value _auth;
        Json::Value _endpoint;
        Json::Value _msg;

        ISocket* _socket;
        BrainCloudRTT::RTTConnectionStatus _rttConnectionStatus;
        std::mutex _socketMutex;
        std::condition_variable _threadsCondition;
        std::mutex _heartBeatMutex;
        std::condition_variable _heartbeatCondition;
        std::atomic<bool> _receivingRunning;
        std::atomic<bool> _heartbeatRunning;

        bool _useWebSocket;

        int _heartbeatSeconds;
        int64_t _lastHeartbeatTime;
        bool _disconnectedWithReason = false;
        int _disconnectReasonCode;
    
        std::mutex _eventQueueMutex;
        std::vector<RTTCallback> _callbackEventQueue;
        std::map<std::string, IRTTCallback*> _callbacks;
    };
};
