// Copyright 2026 bitHeads, Inc. All Rights Reserved.
//
//  ServerCall.cpp
//  BrainCloudLib
//


#include <sstream>
#include "braincloud/BrainCloudClient.h"
#include "braincloud/ServerCall.h"


namespace BrainCloud {

    //////////////////////////////////////////////////////
    // (De)Constructors
    //////////////////////////////////////////////////////

    ServerCall::ServerCall()
        : _callback(NULL)
        , _operation(ServiceOperation::None)
        , _service(ServiceName::None)
        , _isEndOfBundleMarker(false)
    {
    }
    
    /**
     * Constructor
     */
    ServerCall::ServerCall( ServiceName serviceName, ServiceOperation serviceOperation, const Json::Value & data, IServerCallback * callback )
        : _callback(callback)
        , _data(data)
        , _operation(serviceOperation)
        , _service(serviceName)
        , _isEndOfBundleMarker(false)
    {

    }

    /**
     * Destructor
     */
    ServerCall::~ServerCall( ) 
    {
    }

    //////////////////////////////////////////////////////
    // Public methods
    //////////////////////////////////////////////////////

    /**
     * Spit out a JSON object tree based on the contents of this ServerCall.
     *
     * @return Json::Value
     */
    void ServerCall::setOwnedCallback(std::shared_ptr<IServerCallback> callback)
    {
        _ownedCallback = std::move(callback);
        _callback = _ownedCallback.get();
    }

    const Json::Value * ServerCall::getPayload( )
    {
        _payload["service"] = _service.getValue();
        _payload["operation"] = _operation.getValue();
        _payload["data"] = _data;
        return &_payload;
    }

    //////////////////////////////////////////////////////
    // Protected methods
    //////////////////////////////////////////////////////

    //////////////////////////////////////////////////////
    // Private methods
    //////////////////////////////////////////////////////


}  // end namespace
