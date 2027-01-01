#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeChangeSet(ChangeSet const& changeSet);
    LOICOLLECTION_A_NDAPI ll::Expected<ChangeSet> decodeChangeSet(std::string_view data);
    LOICOLLECTION_A_NDAPI std::string encodeChangeSetSigningPayload(
        std::string_view dataset, ChangeSet const& changeSet
    );
    LOICOLLECTION_A_API void signChangeSet(
        std::string_view dataset, ChangeSet& changeSet, NodeIdentity const& identity
    );
    LOICOLLECTION_A_NDAPI bool verifyChangeSetSignature(
        std::string_view dataset, ChangeSet const& changeSet, std::array<std::uint8_t, 32> const& publicKey
    );
    LOICOLLECTION_A_NDAPI std::string encodeVoteSigningPayload(std::uint64_t term, NodeId candidate);
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 64> signVote(
        std::uint64_t term, NodeId candidate, NodeIdentity const& identity
    );
    LOICOLLECTION_A_NDAPI bool verifyVote(
        std::uint64_t term, NodeId candidate, std::array<std::uint8_t, 64> const& signature,
        std::array<std::uint8_t, 32> const& publicKey
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeTableSchema(TableSchema const& schema);
    LOICOLLECTION_A_NDAPI ll::Expected<TableSchema> decodeTableSchema(std::string_view data);

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeChangeSetList(
        std::vector<ChangeSet> const& changeSets
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<ChangeSet>> decodeChangeSetList(std::string_view data);
}
