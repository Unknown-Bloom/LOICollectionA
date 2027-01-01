#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    constexpr std::size_t kMaxBatchLeaves = 128;
    constexpr std::size_t kMaxPackEnvelopes = 32;
    constexpr std::size_t kMaxMerkleDepth = 8;

    struct BatchHeader {
        std::string dataset;
        OriginId origin = 0;
        Seq firstSeq = 0;
        Seq lastSeq = 0;
        std::uint16_t leafCount = 0;
        std::uint64_t payloadBytes = 0;
        std::array<std::uint8_t, 32> root{};
        std::array<std::uint8_t, 64> signature{};
    };

    struct BatchLeaf {
        std::uint16_t index = 0;
        std::string payload;
        std::vector<std::array<std::uint8_t, 32>> proof;
    };

    struct BatchEnvelope {
        BatchHeader header;
        bool partial = false;
        std::vector<BatchLeaf> leaves;
    };

    struct BatchRecord {
        BatchHeader header;
        std::vector<std::array<std::uint8_t, 32>> leafHashes;
    };

    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> batchLeafHash(std::string_view payload);
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> cellDigestLeaf(
        std::string_view table, std::string_view key, std::int32_t col, CellVersion const& version
    );
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> batchMerkleRoot(
        std::vector<std::array<std::uint8_t, 32>> const& leafHashes
    );
    LOICOLLECTION_A_NDAPI std::vector<std::array<std::uint8_t, 32>> batchMerkleProof(
        std::vector<std::array<std::uint8_t, 32>> const& leafHashes, std::size_t index
    );
    LOICOLLECTION_A_NDAPI bool verifyBatchProof(
        std::array<std::uint8_t, 32> const& root, std::array<std::uint8_t, 32> const& leafHash,
        std::size_t index, std::size_t leafCount, std::vector<std::array<std::uint8_t, 32>> const& proof
    );

    LOICOLLECTION_A_NDAPI std::string batchSigningPayload(BatchHeader const& header);
    LOICOLLECTION_A_API void signBatchHeader(BatchHeader& header, NodeIdentity const& identity);
    LOICOLLECTION_A_NDAPI bool verifyBatchHeader(
        BatchHeader const& header, std::array<std::uint8_t, 32> const& publicKey
    );
    LOICOLLECTION_A_NDAPI std::string batchIdentifier(BatchHeader const& header);

    LOICOLLECTION_A_NDAPI ll::Expected<BatchRecord> buildBatch(
        std::string_view dataset, OriginId origin, std::vector<ChangeSet> const& changeSets,
        NodeIdentity const& identity
    );
    LOICOLLECTION_A_NDAPI ll::Expected<BatchEnvelope> makeFullEnvelope(
        BatchRecord const& record, std::vector<ChangeSet> const& changeSets
    );
    LOICOLLECTION_A_NDAPI ll::Expected<BatchEnvelope> buildFullEnvelope(
        std::string_view dataset, OriginId origin, std::vector<ChangeSet> const& changeSets,
        NodeIdentity const& identity, BatchRecord* record = nullptr
    );
    LOICOLLECTION_A_NDAPI ll::Expected<BatchEnvelope> makePartialEnvelope(
        BatchRecord const& record, std::vector<ChangeSet> const& changeSets,
        Seq fromSeq, Seq toSeq
    );
    LOICOLLECTION_A_NDAPI ll::Expected<bool> verifyBatchEnvelope(
        BatchEnvelope const& envelope, std::string_view expectedDataset,
        std::array<std::uint8_t, 32> const& publicKey, std::size_t maxPayloadBytes,
        std::vector<ChangeSet>* decoded = nullptr, BatchRecord* record = nullptr
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeBatchEnvelope(
        BatchEnvelope const& envelope
    );
    LOICOLLECTION_A_NDAPI ll::Expected<BatchEnvelope> decodeBatchEnvelope(std::string_view data);
    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodePack(
        std::vector<BatchEnvelope> const& envelopes
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BatchEnvelope>> decodePack(std::string_view data);
}
