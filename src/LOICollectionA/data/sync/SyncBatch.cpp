#include "LOICollectionA/data/sync/SyncBatch.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

#include "LOICollectionA/data/sync/SyncCodec.h"

namespace LOICollection::data::sync {
    namespace batch_detail {
        constexpr std::string_view kLeafDomain = "LOI-SYNC-BATCH-LEAF-V2";
        constexpr std::string_view kNodeDomain = "LOI-SYNC-BATCH-NODE-V2";
        constexpr std::string_view kHeaderDomain = "LOI-SYNC-BATCH-HEADER-V2";
        constexpr std::uint32_t kPackVersion = 2;
        constexpr std::size_t kMaxFieldBytes = 16u << 20;
        constexpr std::uint32_t kMaxWireItems = 1u << 16;

        class BatchWriter {
        public:
            void u8(std::uint8_t value) { this->mData.push_back(static_cast<char>(value)); }

            void u16(std::uint16_t value) {
                this->mData.push_back(static_cast<char>(value & 0xff));
                this->mData.push_back(static_cast<char>((value >> 8) & 0xff));
            }

            void u32(std::uint32_t value) {
                for (int i = 0; i < 4; ++i)
                    this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
            }

            void u64(std::uint64_t value) {
                for (int i = 0; i < 8; ++i)
                    this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
            }

            void bytes(std::string_view value) {
                this->u32(static_cast<std::uint32_t>(value.size()));
                this->mData.append(value);
            }

            void raw(std::uint8_t const* data, std::size_t size) {
                this->mData.append(reinterpret_cast<char const*>(data), size);
            }

            std::string take() { return std::move(this->mData); }

        private:
            std::string mData;
        };

        class BatchReader {
        public:
            explicit BatchReader(std::string_view data) : mData(data) {}

            bool u8(std::uint8_t& out) {
                if (this->mData.size() < 1)
                    return false;
                out = static_cast<std::uint8_t>(this->mData.front());
                this->mData.remove_prefix(1);
                return true;
            }

            bool u16(std::uint16_t& out) {
                if (this->mData.size() < 2)
                    return false;
                out = static_cast<std::uint16_t>(static_cast<std::uint8_t>(this->mData[0]))
                    | static_cast<std::uint16_t>(static_cast<std::uint8_t>(this->mData[1]) << 8);
                this->mData.remove_prefix(2);
                return true;
            }

            bool u32(std::uint32_t& out) {
                if (this->mData.size() < 4)
                    return false;
                out = 0;
                for (int i = 0; i < 4; ++i)
                    out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
                this->mData.remove_prefix(4);
                return true;
            }

            bool u64(std::uint64_t& out) {
                if (this->mData.size() < 8)
                    return false;
                out = 0;
                for (int i = 0; i < 8; ++i)
                    out |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
                this->mData.remove_prefix(8);
                return true;
            }

            bool bytes(std::string& out) {
                std::uint32_t size = 0;
                if (!this->u32(size) || size > kMaxFieldBytes || this->mData.size() < size)
                    return false;
                out.assign(this->mData.data(), size);
                this->mData.remove_prefix(size);
                return true;
            }

            bool raw(std::uint8_t* out, std::size_t size) {
                if (this->mData.size() < size)
                    return false;
                std::memcpy(out, this->mData.data(), size);
                this->mData.remove_prefix(size);
                return true;
            }

            bool done() const noexcept { return this->mData.empty(); }
            std::size_t remaining() const noexcept { return this->mData.size(); }

        private:
            std::string_view mData;
        };

        std::string leafHashMaterial(std::string_view payload) {
            std::string out(kLeafDomain);
            std::uint32_t size = static_cast<std::uint32_t>(payload.size());
            for (int i = 0; i < 4; ++i)
                out.push_back(static_cast<char>((size >> (i * 8)) & 0xff));
            out.append(payload);
            return out;
        }

        std::string nodeHashMaterial(
            std::array<std::uint8_t, 32> const& left, std::array<std::uint8_t, 32> const& right
        ) {
            std::string out(kNodeDomain);
            out.append(reinterpret_cast<char const*>(left.data()), left.size());
            out.append(reinterpret_cast<char const*>(right.data()), right.size());
            return out;
        }

        std::array<std::uint8_t, 32> hashNode(
            std::array<std::uint8_t, 32> const& left, std::array<std::uint8_t, 32> const& right
        ) {
            return SyncCrypto::hash(nodeHashMaterial(left, right));
        }

        void writeHeader(BatchWriter& writer, BatchHeader const& header) {
            writer.bytes(header.dataset);
            writer.u64(header.origin);
            writer.u64(header.firstSeq);
            writer.u64(header.lastSeq);
            writer.u16(header.leafCount);
            writer.u64(header.payloadBytes);
            writer.raw(header.root.data(), header.root.size());
            writer.raw(header.signature.data(), header.signature.size());
        }

        bool readHeader(BatchReader& reader, BatchHeader& header) {
            if (!reader.bytes(header.dataset) || !reader.u64(header.origin) || !reader.u64(header.firstSeq)
                || !reader.u64(header.lastSeq) || !reader.u16(header.leafCount)
                || !reader.u64(header.payloadBytes) || !reader.raw(header.root.data(), header.root.size())
                || !reader.raw(header.signature.data(), header.signature.size()))
                return false;
            if (header.dataset.empty() || header.leafCount == 0 || header.leafCount > kMaxBatchLeaves)
                return false;
            if (header.lastSeq < header.firstSeq
                || header.lastSeq - header.firstSeq + 1 != header.leafCount)
                return false;
            return true;
        }

        ll::Expected<std::string> encodeSanitized(ChangeSet const& changeSet) {
            bool zero = true;
            for (auto byte : changeSet.signature)
                if (byte != 0) {
                    zero = false;
                    break;
                }
            if (zero)
                return encodeChangeSet(changeSet);
            ChangeSet copy = changeSet;
            copy.signature.fill(0);
            return encodeChangeSet(copy);
        }

        ll::Expected<BatchHeader> headerFrom(
            std::string_view dataset, OriginId origin, std::vector<ChangeSet> const& changeSets,
            std::vector<std::string>* encodedOut = nullptr,
            std::vector<std::array<std::uint8_t, 32>>* hashesOut = nullptr
        ) {
            if (changeSets.empty())
                return ll::makeStringError("cannot build empty batch");
            if (changeSets.size() > kMaxBatchLeaves)
                return ll::makeStringError("batch leaf count exceeds limit");
            BatchHeader header;
            header.dataset = std::string(dataset);
            header.origin = origin;
            header.firstSeq = changeSets.front().seq;
            header.lastSeq = changeSets.back().seq;
            header.leafCount = static_cast<std::uint16_t>(changeSets.size());
            if (header.lastSeq - header.firstSeq + 1 != header.leafCount)
                return ll::makeStringError("batch sequence range is not contiguous");

            std::vector<std::array<std::uint8_t, 32>> hashes;
            hashes.reserve(changeSets.size());
            for (auto const& changeSet : changeSets) {
                if (changeSet.origin != origin || changeSet.seq < header.firstSeq
                    || changeSet.seq > header.lastSeq)
                    return ll::makeStringError("batch changeset is outside header range");
                auto encoded = encodeSanitized(changeSet);
                if (!encoded.has_value())
                    return ll::forwardError(encoded.error());
                header.payloadBytes += encoded->size();
                hashes.push_back(batchLeafHash(*encoded));
                if (encodedOut)
                    encodedOut->push_back(std::move(*encoded));
            }
            header.root = batchMerkleRoot(hashes);
            if (hashesOut)
                *hashesOut = std::move(hashes);
            return header;
        }
    }

    using namespace batch_detail;

    std::array<std::uint8_t, 32> batchLeafHash(std::string_view payload) {
        return SyncCrypto::hash(leafHashMaterial(payload));
    }

    std::array<std::uint8_t, 32> cellDigestLeaf(
        std::string_view table, std::string_view key, std::int32_t col, CellVersion const& version
    ) {
        BatchWriter writer;
        writer.bytes(table);
        writer.bytes(key);
        writer.u32(static_cast<std::uint32_t>(col));
        writer.u64(version.fence);
        writer.u64(static_cast<std::uint64_t>(version.wall));
        writer.u32(version.logic);
        writer.u64(version.node);
        auto payload = writer.take();
        std::string material = "LOI-SYNC-CELL-V2";
        material.append(payload);
        return SyncCrypto::hash(material);
    }

    std::array<std::uint8_t, 32> batchMerkleRoot(
        std::vector<std::array<std::uint8_t, 32>> const& leafHashes
    ) {
        if (leafHashes.empty())
            return {};
        auto level = leafHashes;
        while (level.size() > 1) {
            std::vector<std::array<std::uint8_t, 32>> next;
            next.reserve((level.size() + 1) / 2);
            for (std::size_t i = 0; i < level.size(); i += 2) {
                if (i + 1 < level.size())
                    next.push_back(hashNode(level[i], level[i + 1]));
                else
                    next.push_back(level[i]);
            }
            level = std::move(next);
        }
        return level.front();
    }

    std::vector<std::array<std::uint8_t, 32>> batchMerkleProof(
        std::vector<std::array<std::uint8_t, 32>> const& leafHashes, std::size_t index
    ) {
        std::vector<std::array<std::uint8_t, 32>> proof;
        if (leafHashes.empty() || index >= leafHashes.size())
            return proof;
        auto level = leafHashes;
        auto pos = index;
        while (level.size() > 1) {
            if (pos % 2 == 0 && pos + 1 < level.size())
                proof.push_back(level[pos + 1]);
            else if (pos % 2 == 1)
                proof.push_back(level[pos - 1]);
            std::vector<std::array<std::uint8_t, 32>> next;
            next.reserve((level.size() + 1) / 2);
            for (std::size_t i = 0; i < level.size(); i += 2) {
                if (i + 1 < level.size())
                    next.push_back(hashNode(level[i], level[i + 1]));
                else
                    next.push_back(level[i]);
            }
            level = std::move(next);
            pos /= 2;
        }
        return proof;
    }

    bool verifyBatchProof(
        std::array<std::uint8_t, 32> const& root, std::array<std::uint8_t, 32> const& leafHash,
        std::size_t index, std::size_t leafCount, std::vector<std::array<std::uint8_t, 32>> const& proof
    ) {
        if (leafCount == 0 || leafCount > kMaxBatchLeaves || index >= leafCount)
            return false;
        if (proof.size() > kMaxMerkleDepth)
            return false;
        auto current = leafHash;
        auto pos = index;
        auto count = leafCount;
        std::size_t used = 0;
        while (count > 1) {
            if (pos % 2 == 0) {
                if (pos + 1 < count) {
                    if (used >= proof.size())
                        return false;
                    current = hashNode(current, proof[used++]);
                }
            } else {
                if (used >= proof.size())
                    return false;
                current = hashNode(proof[used++], current);
            }
            pos /= 2;
            count = (count + 1) / 2;
        }
        return used == proof.size() && SyncCrypto::constantTimeEquals(
            std::string_view(reinterpret_cast<char const*>(current.data()), current.size()),
            std::string_view(reinterpret_cast<char const*>(root.data()), root.size())
        );
    }

    std::string batchSigningPayload(BatchHeader const& header) {
        BatchWriter writer;
        writer.bytes(kHeaderDomain);
        writer.bytes(header.dataset);
        writer.u64(header.origin);
        writer.u64(header.firstSeq);
        writer.u64(header.lastSeq);
        writer.u16(header.leafCount);
        writer.u64(header.payloadBytes);
        writer.raw(header.root.data(), header.root.size());
        return writer.take();
    }

    void signBatchHeader(BatchHeader& header, NodeIdentity const& identity) {
        header.signature = SyncCrypto::sign(batchSigningPayload(header), identity.secretKey);
    }

    bool verifyBatchHeader(
        BatchHeader const& header, std::array<std::uint8_t, 32> const& publicKey
    ) {
        return SyncCrypto::verify(header.signature, batchSigningPayload(header), publicKey);
    }

    std::string batchIdentifier(BatchHeader const& header) {
        std::string out = std::to_string(header.origin) + ":" + std::to_string(header.firstSeq) + ":";
        out += SyncCrypto::toHex(header.root.data(), header.root.size());
        return out;
    }

    ll::Expected<BatchRecord> buildBatch(
        std::string_view dataset, OriginId origin, std::vector<ChangeSet> const& changeSets,
        NodeIdentity const& identity
    ) {
        std::vector<std::array<std::uint8_t, 32>> hashes;
        auto header = headerFrom(dataset, origin, changeSets, nullptr, &hashes);
        if (!header.has_value())
            return ll::forwardError(header.error());
        signBatchHeader(*header, identity);
        BatchRecord record;
        record.header = *header;
        record.leafHashes = std::move(hashes);
        return record;
    }

    ll::Expected<BatchEnvelope> buildFullEnvelope(
        std::string_view dataset, OriginId origin, std::vector<ChangeSet> const& changeSets,
        NodeIdentity const& identity, BatchRecord* record
    ) {
        std::vector<std::string> encoded;
        encoded.reserve(changeSets.size());
        std::vector<std::array<std::uint8_t, 32>> hashes;
        auto header = headerFrom(dataset, origin, changeSets, &encoded, &hashes);
        if (!header.has_value())
            return ll::forwardError(header.error());
        signBatchHeader(*header, identity);
        if (record) {
            record->header = *header;
            record->leafHashes = std::move(hashes);
        }
        BatchEnvelope envelope;
        envelope.header = *header;
        envelope.partial = false;
        envelope.leaves.reserve(encoded.size());
        for (std::size_t i = 0; i < encoded.size(); ++i)
            envelope.leaves.push_back(BatchLeaf{ static_cast<std::uint16_t>(i), std::move(encoded[i]), {} });
        return envelope;
    }

    ll::Expected<BatchEnvelope> makeFullEnvelope(
        BatchRecord const& record, std::vector<ChangeSet> const& changeSets
    ) {
        if (changeSets.size() != record.header.leafCount)
            return ll::makeStringError("full batch leaf count mismatch");
        BatchEnvelope envelope;
        envelope.header = record.header;
        envelope.partial = false;
        envelope.leaves.reserve(changeSets.size());
        for (std::size_t i = 0; i < changeSets.size(); ++i) {
            auto encoded = encodeSanitized(changeSets[i]);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            envelope.leaves.push_back(BatchLeaf{ static_cast<std::uint16_t>(i), std::move(*encoded), {} });
        }
        return envelope;
    }

    ll::Expected<BatchEnvelope> makePartialEnvelope(
        BatchRecord const& record, std::vector<ChangeSet> const& changeSets,
        Seq fromSeq, Seq toSeq
    ) {
        if (fromSeq < record.header.firstSeq || toSeq > record.header.lastSeq || fromSeq > toSeq)
            return ll::makeStringError("partial batch range is outside header");
        if (record.leafHashes.size() != record.header.leafCount)
            return ll::makeStringError("batch record leaf hashes are incomplete");
        BatchEnvelope envelope;
        envelope.header = record.header;
        envelope.partial = true;
        for (auto const& changeSet : changeSets) {
            if (changeSet.seq < fromSeq || changeSet.seq > toSeq)
                continue;
            if (changeSet.origin != record.header.origin)
                return ll::makeStringError("partial batch changeset origin mismatch");
            auto index = static_cast<std::size_t>(changeSet.seq - record.header.firstSeq);
            if (index >= record.header.leafCount)
                return ll::makeStringError("partial batch changeset index out of range");
            auto encoded = encodeSanitized(changeSet);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            BatchLeaf leaf;
            leaf.index = static_cast<std::uint16_t>(index);
            leaf.payload = std::move(*encoded);
            leaf.proof = batchMerkleProof(record.leafHashes, index);
            envelope.leaves.push_back(std::move(leaf));
        }
        if (envelope.leaves.empty())
            return ll::makeStringError("partial batch selected no leaves");
        return envelope;
    }

    ll::Expected<bool> verifyBatchEnvelope(
        BatchEnvelope const& envelope, std::string_view expectedDataset,
        std::array<std::uint8_t, 32> const& publicKey, std::size_t maxPayloadBytes,
        std::vector<ChangeSet>* decoded, BatchRecord* record
    ) {
        auto const& header = envelope.header;
        if (!expectedDataset.empty() && header.dataset != expectedDataset)
            return false;
        if (header.dataset.empty() || header.origin == 0 || header.leafCount == 0
            || header.leafCount > kMaxBatchLeaves || header.lastSeq < header.firstSeq
            || header.lastSeq - header.firstSeq + 1 != header.leafCount)
            return false;
        if (header.payloadBytes > maxPayloadBytes)
            return false;
        if (!verifyBatchHeader(header, publicKey))
            return false;
        if (envelope.leaves.empty() || envelope.leaves.size() > header.leafCount)
            return false;

        std::vector<std::array<std::uint8_t, 32>> hashes;
        if (!envelope.partial) {
            if (envelope.leaves.size() != header.leafCount)
                return false;
            hashes.resize(header.leafCount);
        }
        if (decoded)
            decoded->clear();
        std::uint64_t payloadBytes = 0;
        bool firstLeaf = true;
        std::size_t previousIndex = 0;
        for (auto const& leaf : envelope.leaves) {
            if (leaf.index >= header.leafCount || (!firstLeaf && leaf.index <= previousIndex))
                return false;
            firstLeaf = false;
            previousIndex = leaf.index;
            payloadBytes += leaf.payload.size();
            auto changeSet = decodeChangeSet(leaf.payload);
            if (!changeSet.has_value())
                return false;
            if (changeSet->origin != header.origin
                || changeSet->seq != header.firstSeq + leaf.index)
                return false;
            for (auto const& value : changeSet->signature)
                if (value != 0)
                    return false;
            auto hash = batchLeafHash(leaf.payload);
            if (envelope.partial) {
                if (!verifyBatchProof(header.root, hash, leaf.index, header.leafCount, leaf.proof))
                    return false;
            } else {
                hashes[leaf.index] = hash;
            }
            if (decoded)
                decoded->push_back(std::move(*changeSet));
        }
        if (envelope.partial ? payloadBytes > header.payloadBytes : payloadBytes != header.payloadBytes)
            return false;
        if (!envelope.partial) {
            auto root = batchMerkleRoot(hashes);
            if (!SyncCrypto::constantTimeEquals(
                    std::string_view(reinterpret_cast<char const*>(root.data()), root.size()),
                    std::string_view(reinterpret_cast<char const*>(header.root.data()), header.root.size())
                ))
                return false;
            if (record) {
                record->header = header;
                record->leafHashes = std::move(hashes);
            }
        }
        return true;
    }

    ll::Expected<std::string> encodeBatchEnvelope(BatchEnvelope const& envelope) {
        BatchWriter writer;
        writer.u8(1);
        writer.u8(envelope.partial ? 1 : 0);
        writeHeader(writer, envelope.header);
        writer.u16(static_cast<std::uint16_t>(envelope.leaves.size()));
        for (auto const& leaf : envelope.leaves) {
            writer.u16(leaf.index);
            writer.bytes(leaf.payload);
            if (envelope.partial) {
                writer.u16(static_cast<std::uint16_t>(leaf.proof.size()));
                for (auto const& node : leaf.proof)
                    writer.raw(node.data(), node.size());
            }
        }
        return writer.take();
    }

    ll::Expected<BatchEnvelope> decodeBatchEnvelope(std::string_view data) {
        BatchReader reader(data);
        std::uint8_t kind = 0;
        std::uint8_t flags = 0;
        BatchEnvelope envelope;
        if (!reader.u8(kind) || kind != 1 || !reader.u8(flags) || (flags & ~1u) != 0
            || !readHeader(reader, envelope.header))
            return ll::makeStringError("invalid batch envelope header");
        envelope.partial = (flags & 1u) != 0;
        std::uint16_t leafCount = 0;
        if (!reader.u16(leafCount) || leafCount == 0 || leafCount > kMaxBatchLeaves)
            return ll::makeStringError("invalid batch envelope leaf count");
        envelope.leaves.reserve(leafCount);
        for (std::uint16_t i = 0; i < leafCount; ++i) {
            BatchLeaf leaf;
            if (!reader.u16(leaf.index) || !reader.bytes(leaf.payload))
                return ll::makeStringError("truncated batch envelope leaf");
            if (envelope.partial) {
                std::uint16_t proofCount = 0;
                if (!reader.u16(proofCount) || proofCount > kMaxMerkleDepth
                    || proofCount > reader.remaining() / 32)
                    return ll::makeStringError("invalid batch proof length");
                leaf.proof.reserve(proofCount);
                for (std::uint16_t j = 0; j < proofCount; ++j) {
                    std::array<std::uint8_t, 32> node{};
                    if (!reader.raw(node.data(), node.size()))
                        return ll::makeStringError("truncated batch proof");
                    leaf.proof.push_back(node);
                }
            }
            envelope.leaves.push_back(std::move(leaf));
        }
        if (!reader.done())
            return ll::makeStringError("batch envelope has trailing bytes");
        return envelope;
    }

    ll::Expected<std::string> encodePack(std::vector<BatchEnvelope> const& envelopes) {
        if (envelopes.empty() || envelopes.size() > kMaxPackEnvelopes)
            return ll::makeStringError("invalid pack envelope count");
        BatchWriter writer;
        writer.u16(static_cast<std::uint16_t>(kPackVersion));
        writer.u16(static_cast<std::uint16_t>(envelopes.size()));
        for (auto const& envelope : envelopes) {
            auto encoded = encodeBatchEnvelope(envelope);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            writer.bytes(*encoded);
        }
        return writer.take();
    }

    ll::Expected<std::vector<BatchEnvelope>> decodePack(std::string_view data) {
        BatchReader reader(data);
        std::uint16_t version = 0;
        std::uint16_t count = 0;
        if (!reader.u16(version) || version != kPackVersion || !reader.u16(count)
            || count == 0 || count > kMaxPackEnvelopes)
            return ll::makeStringError("invalid pack header");
        std::vector<BatchEnvelope> out;
        out.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            std::string encoded;
            if (!reader.bytes(encoded))
                return ll::makeStringError("truncated pack envelope");
            auto envelope = decodeBatchEnvelope(encoded);
            if (!envelope.has_value())
                return ll::forwardError(envelope.error());
            out.push_back(std::move(*envelope));
        }
        if (!reader.done())
            return ll::makeStringError("pack has trailing bytes");
        return out;
    }
}
