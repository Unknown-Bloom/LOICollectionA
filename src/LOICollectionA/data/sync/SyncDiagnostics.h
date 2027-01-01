#pragma once

#include <string>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace LOICollection::data::sync {
    LOICOLLECTION_A_NDAPI std::string renderDiagnosticsText(SyncMetrics const& metrics);
    LOICOLLECTION_A_NDAPI std::string renderDiagnosticsJson(SyncMetrics const& metrics);
}
