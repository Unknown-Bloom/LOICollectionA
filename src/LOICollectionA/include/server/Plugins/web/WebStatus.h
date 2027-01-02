#pragma once

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::server::Plugins {
    struct WebServerStatus {
        long long nodeId = 0;
        long long playerNodeId = 0;
        double cpuPercent = 0.0;
        double memoryPercent = 0.0;
        double memoryUsedMb = 0.0;
        double memoryTotalMb = 0.0;
        long long uptimeSeconds = 0;
        int onlinePlayers = 0;
        int clusterOnlineNodes = 1;
        bool syncEnabled = false;
    };

    LOICOLLECTION_A_NDAPI WebServerStatus collectWebServerStatus(
        long long nodeId,
        int onlinePlayers,
        long long uptimeSeconds,
        bool syncEnabled
    );
}
