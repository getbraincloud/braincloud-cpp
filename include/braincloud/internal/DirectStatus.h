// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include <string>
#include <vector>

namespace BrainCloud
{
    struct DirectPeerStatus
    {
        std::string cxId;
        int netId;
        const char* state;
        int rttMs;
        int silentMs;
    };

    struct DirectStatus
    {
        const char* stage = "None";
        std::string lobbyId;
        int msLeft = -1;
        std::string lastEvent;
        std::vector<DirectPeerStatus> peers;
    };
}
