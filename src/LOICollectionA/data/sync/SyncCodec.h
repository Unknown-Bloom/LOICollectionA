#pragma once

#include <string>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeChangeSet(ChangeSet const& changeSet);
    LOICOLLECTION_A_NDAPI ll::Expected<ChangeSet> decodeChangeSet(std::string_view data);

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeTableSchema(TableSchema const& schema);
    LOICOLLECTION_A_NDAPI ll::Expected<TableSchema> decodeTableSchema(std::string_view data);

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeChangeSetList(
        std::vector<ChangeSet> const& changeSets
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<ChangeSet>> decodeChangeSetList(std::string_view data);
}
