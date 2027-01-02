#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRandom.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace sync_fuzz_support {
    using namespace LOICollection::data::sync;

    class SplitMix64 {
    public:
        explicit SplitMix64(std::uint64_t seed) : mState(seed) {}

        std::uint64_t next() {
            this->mState += 0x9E3779B97F4A7C15ull;
            std::uint64_t value = this->mState;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        std::size_t below(std::size_t bound) {
            return bound == 0 ? 0 : static_cast<std::size_t>(this->next() % bound);
        }

        std::string blob(std::size_t maxLength) {
            std::string out(this->below(maxLength + 1), '\0');
            for (char& byte : out)
                byte = static_cast<char>(this->next());
            return out;
        }

    private:
        std::uint64_t mState;
    };

    class FuzzRandom final : public ISyncRandom {
    public:
        explicit FuzzRandom(std::uint64_t seed) : mRng(seed) {}

        void fillBytes(std::uint8_t* out, std::size_t size) override {
            for (std::size_t i = 0; i < size; ++i)
                out[i] = static_cast<std::uint8_t>(this->mRng.next() >> 56);
        }

        std::uint64_t nextU64() override { return this->mRng.next(); }

    private:
        SplitMix64 mRng;
    };

    std::string mutateBytes(std::string input, SplitMix64& rng) {
        const std::size_t rounds = 1 + rng.below(6);
        for (std::size_t round = 0; round < rounds; ++round) {
            switch (rng.below(7)) {
                case 0:
                    if (!input.empty())
                        input[rng.below(input.size())] = static_cast<char>(rng.next());
                    break;
                case 1:
                    if (!input.empty())
                        input[rng.below(input.size())] ^= static_cast<char>(1u << rng.below(8));
                    break;
                case 2:
                    if (!input.empty())
                        input.erase(rng.below(input.size()), 1 + rng.below(4));
                    break;
                case 3:
                    input.insert(
                        rng.below(input.size() + 1), 1 + rng.below(4), static_cast<char>(rng.next())
                    );
                    break;
                case 4:
                    if (!input.empty())
                        input.resize(rng.below(input.size()));
                    break;
                case 5:
                    if (!input.empty()) {
                        const std::size_t pos = rng.below(input.size());
                        const std::size_t length = std::min(input.size() - pos, 1 + rng.below(8));
                        for (std::size_t i = 0; i < length; ++i)
                            input[pos + i] = static_cast<char>(rng.next());
                    }
                    break;
                default: {
                    std::string pattern;
                    const auto pick = rng.below(3);
                    if (pick == 0)
                        pattern.assign(4, '\xff');
                    else if (pick == 1)
                        pattern.assign(8, '\x7f');
                    else
                        pattern.assign(4, '\0');
                    const std::size_t pos = rng.below(input.size() + 1);
                    if (pos + pattern.size() <= input.size())
                        input.replace(pos, pattern.size(), pattern);
                    else
                        input.append(pattern);
                    break;
                }
            }
        }
        return input;
    }

    template <typename Result>
    bool batchAccepted(Result const& result) {
        return result.has_value() && result.value();
    }

    template <std::size_t N>
    std::array<std::uint8_t, N> fillArray(std::uint8_t start) {
        std::array<std::uint8_t, N> out{};
        for (std::size_t i = 0; i < N; ++i)
            out[i] = static_cast<std::uint8_t>(start + static_cast<std::uint8_t>(i * 3 + 1));
        return out;
    }

    HandshakePeer makePeer(NodeId nodeId) {
        HandshakePeer peer;
        peer.nodeId = nodeId;
        peer.timestampMs = 1700000000000 + static_cast<std::int64_t>(nodeId);
        for (std::size_t i = 0; i < 32; ++i) {
            peer.nonce[i] = static_cast<std::uint8_t>(i + 1);
            peer.identityKey[i] = static_cast<std::uint8_t>(i + 33);
            peer.ephemeralKey[i] = static_cast<std::uint8_t>(i + 65);
        }
        return peer;
    }

    std::string sampleText() {
        std::string out;
        out.reserve(48);
        for (std::size_t i = 0; i < 48; ++i)
            out.push_back(static_cast<char>((i * 37) & 0xff));
        return out;
    }

    ChangeSet makeChangeSet(OriginId origin, Seq seq) {
        ChangeSet changeSet;
        changeSet.origin = origin;
        changeSet.seq = seq;
        changeSet.hlc = Hlc{
            1700000000000 + static_cast<std::int64_t>(seq),
            static_cast<std::uint32_t>(seq % 7)
        };

        RowChange row;
        row.table = "records";
        row.key = "row:" + std::to_string(seq);
        row.kind = ChangeKind::Upsert;
        row.origin = origin;
        row.hlc = changeSet.hlc;
        row.fence = seq;
        row.cells.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, "Alice" });
        row.cells.push_back(BlockProp{ 1, PayloadType::Int, 42, 0.0, std::string() });
        row.cells.push_back(BlockProp{ 2, PayloadType::Double, 0, 3.5, std::string() });
        row.cells.push_back(BlockProp{ 3, PayloadType::Blob, 0, 0.0, std::string(3, '\x7f') });
        for (std::size_t i = 0; i < row.cells.size(); ++i)
            row.versions.push_back(CellVersion{
                changeSet.hlc.wall + static_cast<std::int64_t>(i),
                static_cast<std::uint32_t>(i),
                origin,
                seq
            });
        changeSet.rows.push_back(std::move(row));

        RowChange tombstone;
        tombstone.table = "records";
        tombstone.key = "deleted:" + std::to_string(seq);
        tombstone.kind = ChangeKind::Delete;
        tombstone.origin = origin;
        tombstone.hlc = changeSet.hlc;
        tombstone.fence = seq;
        changeSet.rows.push_back(std::move(tombstone));

        RowChange cleared;
        cleared.table = "records";
        cleared.key = "cleared:" + std::to_string(seq);
        cleared.kind = ChangeKind::Clear;
        cleared.origin = origin;
        cleared.hlc = changeSet.hlc;
        cleared.fence = seq;
        changeSet.rows.push_back(std::move(cleared));
        return changeSet;
    }

    TableSchema makeSchema() {
        TableSchema schema;
        schema.dataset = "data:test";
        schema.name = "records";
        schema.version = 3;
        schema.typeName = "RecordTable";
        schema.mode = 1;
        schema.columns.push_back(ColumnSchema{ "name", ColumnAffinity::Text, true });
        schema.columns.push_back(ColumnSchema{ "count", ColumnAffinity::Integer, false });
        schema.columns.push_back(ColumnSchema{ "score", ColumnAffinity::Real, true });
        schema.columns.push_back(ColumnSchema{ "raw", ColumnAffinity::Blob, false });
        return schema;
    }

    SyncMessage makeRichMessage() {
        SyncMessage message;
        message.sourceNode = 1;
        message.targetNode = 2;
        message.msgId = 99;
        message.ttl = 7;
        message.term = 11;
        message.epoch = 3;
        message.nodeId = 2;
        message.leaderId = 1;
        message.origin = 1;
        message.fromSeq = 10;
        message.toSeq = 12;
        message.valueA = 0x12345678ull;
        message.valueB = 0x9abcdef0ull;
        message.flag = true;
        message.hlc = Hlc{ 1700000000000, 4 };
        message.dataset = "data:test";
        message.text = sampleText();
        message.applied.emplace_back(1, 10);
        message.applied.emplace_back(2, 20);
        message.extents.push_back(VectorExtent{ 1, 5, 30, 4, true });
        message.extents.push_back(VectorExtent{ 2, 1, 1, 0, false });
        message.tree.emplace_back(1, 0);
        message.tree.emplace_back(2, 1);
        message.tree.emplace_back(3, 1);
        message.changeSets.push_back(makeChangeSet(1, 10));
        message.schemas.push_back(makeSchema());
        message.proofs.push_back(VoteProof{ 1, fillArray<64>(23) });
        message.digests.push_back(OriginDigest{ 1, 10, 42, fillArray<32>(29) });
        message.hash = fillArray<32>(11);
        message.signature = fillArray<64>(17);
        return message;
    }

    SnapshotManifestData makeManifest() {
        SnapshotManifestData manifest;
        manifest.dataset = "data:test";
        manifest.origin = 5;
        manifest.generation = 9;
        manifest.watermarkSeq = 100;
        manifest.pageCount = 3;
        manifest.totalBytes = 12345;
        manifest.root = fillArray<32>(41);
        return manifest;
    }
}

TEST(SyncFuzzTest, HandshakeCodecsRejectMalformedInput) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    auto peer = makePeer(7);
    auto encodedHello = encodeHello(HandshakeHello{ 3, peer });
    ASSERT_TRUE(encodedHello.has_value());
    auto decodedHello = decodeHello(*encodedHello);
    ASSERT_TRUE(decodedHello.has_value());
    EXPECT_EQ(decodedHello->version, 3u);
    EXPECT_EQ(decodedHello->peer.nodeId, peer.nodeId);
    EXPECT_EQ(decodedHello->peer.timestampMs, peer.timestampMs);
    EXPECT_EQ(decodedHello->peer.nonce, peer.nonce);
    EXPECT_EQ(decodedHello->peer.identityKey, peer.identityKey);
    EXPECT_EQ(decodedHello->peer.ephemeralKey, peer.ephemeralKey);
    EXPECT_FALSE(encodeHello(HandshakeHello{ 2, peer }).has_value());

    for (std::size_t cut = 0; cut < encodedHello->size(); ++cut)
        EXPECT_FALSE(decodeHello(std::string_view(*encodedHello).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeHello(*encodedHello + std::string(1, '\0')).has_value());

    HandshakeProof proof;
    proof.peer = peer;
    proof.pskProof = fillArray<32>(3);
    proof.signature = fillArray<64>(9);
    auto encodedProof = encodeHandshakeProof(proof);
    ASSERT_TRUE(encodedProof.has_value());
    auto decodedProof = decodeHandshakeProof(*encodedProof);
    ASSERT_TRUE(decodedProof.has_value());
    EXPECT_EQ(decodedProof->peer.nodeId, peer.nodeId);
    EXPECT_EQ(decodedProof->pskProof, proof.pskProof);
    EXPECT_EQ(decodedProof->signature, proof.signature);

    for (std::size_t cut = 0; cut < encodedProof->size(); ++cut)
        EXPECT_FALSE(decodeHandshakeProof(std::string_view(*encodedProof).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeHandshakeProof(*encodedProof + std::string(1, '\0')).has_value());

    SplitMix64 rng(0x1D872B41ull);
    for (std::size_t round = 0; round < 3000; ++round) {
        const std::string& seed = (round % 2 == 0) ? *encodedHello : *encodedProof;
        std::string mutated = mutateBytes(seed, rng);

        auto hello = decodeHello(mutated);
        if (mutated.size() != encodedHello->size()) {
            EXPECT_FALSE(hello.has_value());
        }
        if (hello.has_value()) {
            auto again = encodeHello(*hello);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeHello(*again).has_value());
        }

        auto decoded = decodeHandshakeProof(mutated);
        if (mutated.size() != encodedProof->size()) {
            EXPECT_FALSE(decoded.has_value());
        }
        if (decoded.has_value()) {
            auto again = encodeHandshakeProof(*decoded);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeHandshakeProof(*again).has_value());
        }

        std::string garbage = rng.blob(300);
        auto garbageHello = decodeHello(garbage);
        if (garbage.size() != encodedHello->size()) {
            EXPECT_FALSE(garbageHello.has_value());
        }
        auto garbageProof = decodeHandshakeProof(garbage);
        if (garbage.size() != encodedProof->size()) {
            EXPECT_FALSE(garbageProof.has_value());
        }
    }
}

TEST(SyncFuzzTest, PlainAndMessageCodecsSurviveMutation) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    auto message = makeRichMessage();
    auto encodedMessage = encodeMessage(message);
    ASSERT_TRUE(encodedMessage.has_value());

    for (std::uint32_t raw = 1; raw <= static_cast<std::uint32_t>(MessageType::PreVoteResponse); ++raw) {
        auto decoded = decodeMessage(static_cast<MessageType>(raw), *encodedMessage);
        ASSERT_TRUE(decoded.has_value());
        EXPECT_EQ(decoded->sourceNode, message.sourceNode);
        EXPECT_EQ(decoded->targetNode, message.targetNode);
        EXPECT_EQ(decoded->msgId, message.msgId);
        EXPECT_EQ(decoded->ttl, message.ttl);
        EXPECT_EQ(decoded->term, message.term);
        EXPECT_EQ(decoded->epoch, message.epoch);
        EXPECT_EQ(decoded->nodeId, message.nodeId);
        EXPECT_EQ(decoded->leaderId, message.leaderId);
        EXPECT_EQ(decoded->origin, message.origin);
        EXPECT_EQ(decoded->fromSeq, message.fromSeq);
        EXPECT_EQ(decoded->toSeq, message.toSeq);
        EXPECT_EQ(decoded->valueA, message.valueA);
        EXPECT_EQ(decoded->valueB, message.valueB);
        EXPECT_EQ(decoded->flag, message.flag);
        EXPECT_EQ(decoded->hlc, message.hlc);
        EXPECT_EQ(decoded->dataset, message.dataset);
        EXPECT_EQ(decoded->text, message.text);
        EXPECT_EQ(decoded->applied, message.applied);
        ASSERT_EQ(decoded->extents.size(), message.extents.size());
        EXPECT_EQ(decoded->extents[0].maxSeq, message.extents[0].maxSeq);
        EXPECT_EQ(decoded->extents[1].origin, message.extents[1].origin);
        EXPECT_EQ(decoded->tree, message.tree);
        ASSERT_EQ(decoded->changeSets.size(), 1u);
        EXPECT_EQ(decoded->changeSets[0].origin, 1u);
        EXPECT_EQ(decoded->changeSets[0].seq, 10u);
        ASSERT_EQ(decoded->changeSets[0].rows.size(), 3u);
        EXPECT_EQ(decoded->changeSets[0].rows[0].cells[0].textValue, "Alice");
        ASSERT_EQ(decoded->changeSets[0].rows[0].versions.size(), 4u);
        EXPECT_EQ(decoded->changeSets[0].rows[0].versions[2].fence, 10u);
        ASSERT_EQ(decoded->schemas.size(), 1u);
        EXPECT_EQ(decoded->schemas[0].name, "records");
        EXPECT_EQ(decoded->schemas[0].columns.size(), 4u);
        ASSERT_EQ(decoded->proofs.size(), 1u);
        EXPECT_EQ(decoded->proofs[0].voter, 1u);
        EXPECT_EQ(decoded->proofs[0].signature, message.proofs[0].signature);
        ASSERT_EQ(decoded->digests.size(), 1u);
        EXPECT_EQ(decoded->digests[0].root, message.digests[0].root);
        EXPECT_EQ(decoded->hash, message.hash);
        EXPECT_EQ(decoded->signature, message.signature);
    }

    for (std::size_t cut = 0; cut < encodedMessage->size(); ++cut)
        EXPECT_FALSE(
            decodeMessage(MessageType::ChangeBatch, std::string_view(*encodedMessage).substr(0, cut)).has_value()
        );
    EXPECT_FALSE(decodeMessage(MessageType::ChangeBatch, *encodedMessage + std::string(1, '\0')).has_value());

    for (std::uint32_t raw = 1; raw <= static_cast<std::uint32_t>(MessageType::PreVoteResponse); ++raw) {
        auto type = static_cast<MessageType>(raw);
        auto body = encodePlainBody(type, message.text);
        auto decoded = decodePlainBody(body);
        ASSERT_TRUE(decoded.has_value());
        EXPECT_EQ(decoded->type, type);
        EXPECT_EQ(decoded->payload, message.text);
        EXPECT_EQ(encodePlainBody(decoded->type, decoded->payload), body);
        for (std::size_t cut = 0; cut < body.size(); ++cut)
            EXPECT_FALSE(decodePlainBody(std::string_view(body).substr(0, cut)).has_value());
        EXPECT_FALSE(decodePlainBody(body + std::string(1, '\0')).has_value());
    }
    EXPECT_FALSE(decodePlainBody(encodePlainBody(static_cast<MessageType>(0), "x")).has_value());
    EXPECT_FALSE(decodePlainBody(encodePlainBody(static_cast<MessageType>(46), "x")).has_value());
    EXPECT_FALSE(
        decodePlainBody(encodePlainBody(static_cast<MessageType>(0xFFFFFFFFu), "x")).has_value()
    );

    SplitMix64 rng(0x6C8E9CF5ull);
    for (std::size_t round = 0; round < 2000; ++round) {
        std::string mutated = mutateBytes(*encodedMessage, rng);
        auto decoded = decodeMessage(MessageType::ChangeBatch, mutated);
        if (decoded.has_value()) {
            auto again = encodeMessage(*decoded);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeMessage(MessageType::ChangeBatch, *again).has_value());
        }

        auto frame = decodePlainBody(mutated);
        if (frame.has_value()) {
            EXPECT_EQ(encodePlainBody(frame->type, frame->payload), mutated);
        }

        std::string garbage = rng.blob(1024);
        auto garbageMessage = decodeMessage(MessageType::Vectors, garbage);
        if (garbageMessage.has_value()) {
            auto again = encodeMessage(*garbageMessage);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeMessage(MessageType::Vectors, *again).has_value());
        }
        auto garbageFrame = decodePlainBody(garbage);
        if (garbageFrame.has_value()) {
            EXPECT_EQ(encodePlainBody(garbageFrame->type, garbageFrame->payload), garbage);
        }
    }
}

TEST(SyncFuzzTest, ChangeSetAndSchemaCodecsSurviveMutation) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    FuzzRandom random(0x31F5A7C9ull);
    auto identity = SyncCrypto::generateIdentity(random);

    auto changeSet = makeChangeSet(7, 3);
    signChangeSet("data:test", changeSet, identity);
    EXPECT_TRUE(verifyChangeSetSignature("data:test", changeSet, identity.publicKey));
    EXPECT_FALSE(verifyChangeSetSignature("data:other", changeSet, identity.publicKey));

    auto encodedChangeSet = encodeChangeSet(changeSet);
    ASSERT_TRUE(encodedChangeSet.has_value());
    auto decodedChangeSet = decodeChangeSet(*encodedChangeSet);
    ASSERT_TRUE(decodedChangeSet.has_value());
    EXPECT_EQ(decodedChangeSet->origin, changeSet.origin);
    EXPECT_EQ(decodedChangeSet->seq, changeSet.seq);
    EXPECT_EQ(decodedChangeSet->hlc, changeSet.hlc);
    EXPECT_EQ(decodedChangeSet->signature, changeSet.signature);
    ASSERT_EQ(decodedChangeSet->rows.size(), 3u);
    EXPECT_EQ(decodedChangeSet->rows[0].key, "row:3");
    ASSERT_EQ(decodedChangeSet->rows[0].cells.size(), 4u);
    EXPECT_EQ(decodedChangeSet->rows[0].cells[0].textValue, "Alice");
    EXPECT_EQ(decodedChangeSet->rows[0].cells[2].realValue, 3.5);
    EXPECT_EQ(decodedChangeSet->rows[1].kind, ChangeKind::Delete);
    EXPECT_TRUE(verifyChangeSetSignature("data:test", *decodedChangeSet, identity.publicKey));

    auto tamperedCell = changeSet;
    tamperedCell.rows[0].cells[0].textValue = "Mallory";
    EXPECT_FALSE(verifyChangeSetSignature("data:test", tamperedCell, identity.publicKey));
    auto tamperedSeq = changeSet;
    tamperedSeq.seq += 1;
    EXPECT_FALSE(verifyChangeSetSignature("data:test", tamperedSeq, identity.publicKey));

    for (std::size_t cut = 0; cut < encodedChangeSet->size(); ++cut)
        EXPECT_FALSE(decodeChangeSet(std::string_view(*encodedChangeSet).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeChangeSet(*encodedChangeSet + std::string(1, '\0')).has_value());

    auto schema = makeSchema();
    auto encodedSchema = encodeTableSchema(schema);
    ASSERT_TRUE(encodedSchema.has_value());
    auto decodedSchema = decodeTableSchema(*encodedSchema);
    ASSERT_TRUE(decodedSchema.has_value());
    EXPECT_EQ(decodedSchema->dataset, schema.dataset);
    EXPECT_EQ(decodedSchema->name, schema.name);
    EXPECT_EQ(decodedSchema->version, schema.version);
    EXPECT_EQ(decodedSchema->typeName, schema.typeName);
    EXPECT_EQ(decodedSchema->mode, schema.mode);
    EXPECT_EQ(decodedSchema->fingerprint(), schema.fingerprint());
    ASSERT_EQ(decodedSchema->columns.size(), schema.columns.size());
    EXPECT_EQ(decodedSchema->columns[2].name, "score");
    EXPECT_EQ(decodedSchema->columns[2].affinity, ColumnAffinity::Real);
    EXPECT_TRUE(decodedSchema->columns[2].indexed);

    for (std::size_t cut = 0; cut < encodedSchema->size(); ++cut)
        EXPECT_FALSE(decodeTableSchema(std::string_view(*encodedSchema).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeTableSchema(*encodedSchema + std::string(1, '\0')).has_value());

    std::vector<ChangeSet> list{ changeSet, makeChangeSet(7, 4) };
    auto encodedList = encodeChangeSetList(list);
    ASSERT_TRUE(encodedList.has_value());
    auto decodedList = decodeChangeSetList(*encodedList);
    ASSERT_TRUE(decodedList.has_value());
    ASSERT_EQ(decodedList->size(), 2u);
    EXPECT_EQ((*decodedList)[0].seq, 3u);
    EXPECT_EQ((*decodedList)[1].seq, 4u);
    EXPECT_TRUE(verifyChangeSetSignature("data:test", (*decodedList)[0], identity.publicKey));

    for (std::size_t cut = 0; cut < encodedList->size(); ++cut)
        EXPECT_FALSE(decodeChangeSetList(std::string_view(*encodedList).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeChangeSetList(*encodedList + std::string(1, '\0')).has_value());

    auto vote = signVote(11, 3, identity);
    EXPECT_TRUE(verifyVote(11, 3, vote, identity.publicKey));
    EXPECT_FALSE(verifyVote(12, 3, vote, identity.publicKey));
    EXPECT_FALSE(verifyVote(11, 4, vote, identity.publicKey));
    auto badVote = vote;
    badVote[0] ^= 1;
    EXPECT_FALSE(verifyVote(11, 3, badVote, identity.publicKey));

    SplitMix64 rng(0x8F3C2D17ull);
    for (std::size_t round = 0; round < 2000; ++round) {
        std::string mutated = mutateBytes(*encodedChangeSet, rng);
        auto decoded = decodeChangeSet(mutated);
        if (decoded.has_value()) {
            auto again = encodeChangeSet(*decoded);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeChangeSet(*again).has_value());
        }

        std::string mutatedSchema = mutateBytes(*encodedSchema, rng);
        auto schemaDecoded = decodeTableSchema(mutatedSchema);
        if (schemaDecoded.has_value()) {
            auto again = encodeTableSchema(*schemaDecoded);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeTableSchema(*again).has_value());
            EXPECT_FALSE(schemaDecoded->fingerprint().empty());
        }

        std::string mutatedList = mutateBytes(*encodedList, rng);
        auto listDecoded = decodeChangeSetList(mutatedList);
        if (listDecoded.has_value()) {
            auto again = encodeChangeSetList(*listDecoded);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeChangeSetList(*again).has_value());
        }

        std::string garbage = rng.blob(512);
        auto garbageChangeSet = decodeChangeSet(garbage);
        if (garbageChangeSet.has_value()) {
            auto again = encodeChangeSet(*garbageChangeSet);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeChangeSet(*again).has_value());
        }
        auto garbageSchema = decodeTableSchema(garbage);
        if (garbageSchema.has_value()) {
            auto again = encodeTableSchema(*garbageSchema);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeTableSchema(*again).has_value());
        }
        auto garbageList = decodeChangeSetList(garbage);
        if (garbageList.has_value()) {
            auto again = encodeChangeSetList(*garbageList);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeChangeSetList(*again).has_value());
        }

        auto garbageVote = fillArray<64>(static_cast<std::uint8_t>(rng.next()));
        EXPECT_FALSE(verifyVote(
            static_cast<std::uint64_t>(round), 3, garbageVote, identity.publicKey
        ));
    }
}

TEST(SyncFuzzTest, BatchEnvelopeAndPackRejectCorruption) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    FuzzRandom random(0x4E9A1B77ull);
    auto identity = SyncCrypto::generateIdentity(random);
    auto otherIdentity = SyncCrypto::generateIdentity(random);
    std::vector<ChangeSet> sets{
        makeChangeSet(5, 1),
        makeChangeSet(5, 2),
        makeChangeSet(5, 3)
    };

    BatchRecord record{};
    auto full = buildFullEnvelope("data:test", 5, sets, identity, &record);
    ASSERT_TRUE(full.has_value());
    auto encodedFull = encodeBatchEnvelope(*full);
    ASSERT_TRUE(encodedFull.has_value());
    auto decodedFull = decodeBatchEnvelope(*encodedFull);
    ASSERT_TRUE(decodedFull.has_value());
    EXPECT_FALSE(decodedFull->partial);

    std::vector<ChangeSet> decodedSets;
    BatchRecord verifiedRecord{};
    auto verifiedFull = verifyBatchEnvelope(
        *decodedFull, "data:test", identity.publicKey, 1u << 20, &decodedSets, &verifiedRecord
    );
    ASSERT_TRUE(verifiedFull.has_value());
    EXPECT_TRUE(verifiedFull.value());
    ASSERT_EQ(decodedSets.size(), sets.size());
    for (std::size_t i = 0; i < sets.size(); ++i) {
        EXPECT_EQ(decodedSets[i].origin, 5u);
        EXPECT_EQ(decodedSets[i].seq, i + 1);
    }
    EXPECT_EQ(verifiedRecord.leafHashes.size(), sets.size());

    auto partial = makePartialEnvelope(record, sets, 2, 3);
    ASSERT_TRUE(partial.has_value());
    auto encodedPartial = encodeBatchEnvelope(*partial);
    ASSERT_TRUE(encodedPartial.has_value());
    auto decodedPartial = decodeBatchEnvelope(*encodedPartial);
    ASSERT_TRUE(decodedPartial.has_value());
    EXPECT_TRUE(decodedPartial->partial);

    std::vector<ChangeSet> partialSets;
    auto verifiedPartial = verifyBatchEnvelope(
        *decodedPartial, "data:test", identity.publicKey, 1u << 20, &partialSets
    );
    ASSERT_TRUE(verifiedPartial.has_value());
    EXPECT_TRUE(verifiedPartial.value());
    ASSERT_EQ(partialSets.size(), 2u);
    EXPECT_EQ(partialSets[0].seq, 2u);
    EXPECT_EQ(partialSets[1].seq, 3u);

    auto encodedPack = encodePack(std::vector<BatchEnvelope>{ *full, *partial });
    ASSERT_TRUE(encodedPack.has_value());
    auto decodedPack = decodePack(*encodedPack);
    ASSERT_TRUE(decodedPack.has_value());
    ASSERT_EQ(decodedPack->size(), 2u);
    EXPECT_FALSE((*decodedPack)[0].partial);
    EXPECT_TRUE((*decodedPack)[1].partial);

    auto changedLeaf = *full;
    ChangeSet modified = sets[1];
    modified.rows[0].cells[0].textValue = "Mallory";
    auto modifiedEncoded = encodeChangeSet(modified);
    ASSERT_TRUE(modifiedEncoded.has_value());
    changedLeaf.leaves[1].payload = *modifiedEncoded;
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        changedLeaf, "data:test", identity.publicKey, 1u << 20
    )));

    auto badSignature = *full;
    badSignature.header.signature[0] ^= 1;
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        badSignature, "data:test", identity.publicKey, 1u << 20
    )));

    auto badDataset = *full;
    badDataset.header.dataset = "data:other";
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        badDataset, "data:test", identity.publicKey, 1u << 20
    )));

    auto badKey = *full;
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        badKey, "data:test", otherIdentity.publicKey, 1u << 20
    )));

    auto fullPayload = full->header.payloadBytes;
    ASSERT_GT(fullPayload, 0u);
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        *full, "data:test", identity.publicKey, fullPayload - 1
    )));

    auto badIndex = *full;
    badIndex.leaves[0].index = 2;
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        badIndex, "data:test", identity.publicKey, 1u << 20
    )));

    auto badPartial = *partial;
    ASSERT_FALSE(badPartial.leaves.empty());
    ASSERT_FALSE(badPartial.leaves[0].proof.empty());
    badPartial.leaves[0].proof[0][0] ^= 1;
    EXPECT_FALSE(batchAccepted(verifyBatchEnvelope(
        badPartial, "data:test", identity.publicKey, 1u << 20
    )));

    for (std::size_t cut = 0; cut < encodedFull->size(); ++cut)
        EXPECT_FALSE(decodeBatchEnvelope(std::string_view(*encodedFull).substr(0, cut)).has_value());
    for (std::size_t cut = 0; cut < encodedPartial->size(); ++cut)
        EXPECT_FALSE(decodeBatchEnvelope(std::string_view(*encodedPartial).substr(0, cut)).has_value());
    for (std::size_t cut = 0; cut < encodedPack->size(); ++cut)
        EXPECT_FALSE(decodePack(std::string_view(*encodedPack).substr(0, cut)).has_value());
    EXPECT_FALSE(decodeBatchEnvelope(*encodedFull + std::string(1, '\0')).has_value());
    EXPECT_FALSE(decodePack(*encodedPack + std::string(1, '\0')).has_value());

    SplitMix64 rng(0xC3A5F17Bull);
    for (std::size_t round = 0; round < 1200; ++round) {
        switch (round % 3) {
            case 0: {
                std::string mutated = mutateBytes(*encodedFull, rng);
                auto decoded = decodeBatchEnvelope(mutated);
                if (decoded.has_value()) {
                    auto again = encodeBatchEnvelope(*decoded);
                    ASSERT_TRUE(again.has_value());
                    EXPECT_TRUE(decodeBatchEnvelope(*again).has_value());
                    auto checked = verifyBatchEnvelope(
                        *decoded, "data:test", identity.publicKey, 1u << 20
                    );
                    if (batchAccepted(checked)) {
                        EXPECT_TRUE(verifyBatchHeader(decoded->header, identity.publicKey));
                    }
                }
                break;
            }
            case 1: {
                std::string mutated = mutateBytes(*encodedPartial, rng);
                auto decoded = decodeBatchEnvelope(mutated);
                if (decoded.has_value()) {
                    auto again = encodeBatchEnvelope(*decoded);
                    ASSERT_TRUE(again.has_value());
                    EXPECT_TRUE(decodeBatchEnvelope(*again).has_value());
                    auto checked = verifyBatchEnvelope(
                        *decoded, "data:test", identity.publicKey, 1u << 20
                    );
                    if (batchAccepted(checked)) {
                        EXPECT_TRUE(verifyBatchHeader(decoded->header, identity.publicKey));
                    }
                }
                break;
            }
            default: {
                std::string mutated = mutateBytes(*encodedPack, rng);
                auto decoded = decodePack(mutated);
                if (decoded.has_value()) {
                    auto again = encodePack(*decoded);
                    ASSERT_TRUE(again.has_value());
                    EXPECT_TRUE(decodePack(*again).has_value());
                }
                break;
            }
        }

        std::string garbage = rng.blob(1024);
        auto garbageEnvelope = decodeBatchEnvelope(garbage);
        if (garbageEnvelope.has_value()) {
            auto again = encodeBatchEnvelope(*garbageEnvelope);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodeBatchEnvelope(*again).has_value());
        }
        auto garbagePack = decodePack(garbage);
        if (garbagePack.has_value()) {
            auto again = encodePack(*garbagePack);
            ASSERT_TRUE(again.has_value());
            EXPECT_TRUE(decodePack(*again).has_value());
        }
    }
}

TEST(SyncFuzzTest, SecureSessionRejectsMutatedAndReplayedFrames) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    std::array<std::uint8_t, 32> i2r{};
    std::array<std::uint8_t, 32> r2i{};
    for (std::size_t i = 0; i < 32; ++i) {
        i2r[i] = static_cast<std::uint8_t>(i + 1);
        r2i[i] = static_cast<std::uint8_t>(i + 101);
    }

    SecureSession empty;
    EXPECT_FALSE(empty.seal(MessageType::Ping, "x").has_value());
    EXPECT_FALSE(empty.open(std::string(64, 'x')).has_value());

    SecureSession sender(i2r, r2i, 3, 1u << 20);
    SecureSession receiver(r2i, i2r, 3, 1u << 20);
    constexpr std::array<MessageType, 8> types{
        MessageType::Ping,
        MessageType::Pong,
        MessageType::Vectors,
        MessageType::ChangeBatch,
        MessageType::SnapshotPage,
        MessageType::IdentityAnnounce,
        MessageType::PreVoteRequest,
        MessageType::PreVoteResponse
    };

    SplitMix64 rng(0x7B9D3E15ull);
    std::vector<std::string> history;
    for (std::size_t round = 0; round < 80; ++round) {
        std::string payload = rng.blob(128);
        auto sealed = sender.seal(types[rng.below(types.size())], payload);
        ASSERT_TRUE(sealed.has_value());

        std::string tampered = *sealed;
        tampered[rng.below(tampered.size())] ^= static_cast<char>(1u << rng.below(8));
        EXPECT_FALSE(receiver.open(tampered).has_value());

        for (std::size_t attempt = 0; attempt < 3; ++attempt) {
            SecureSession probe = receiver;
            std::string bad = *sealed;
            switch (rng.below(4)) {
                case 0:
                    bad[rng.below(bad.size())] ^= static_cast<char>(1u << rng.below(8));
                    break;
                case 1:
                    bad.resize(rng.below(bad.size()));
                    break;
                case 2:
                    bad.push_back(static_cast<char>(rng.next()));
                    break;
                default:
                    bad[4 + rng.below(8)] ^= 1;
                    break;
            }
            EXPECT_NE(bad, *sealed);
            EXPECT_FALSE(probe.open(bad).has_value());
            std::string junk = rng.blob(64);
            auto junkOpen = probe.open(junk);
            if (junk.size() < 32) {
                EXPECT_FALSE(junkOpen.has_value());
            }
        }

        if (!history.empty()) {
            EXPECT_FALSE(receiver.open(history.back()).has_value());
            EXPECT_FALSE(receiver.open(history.front()).has_value());
        }

        auto opened = receiver.open(*sealed);
        ASSERT_TRUE(opened.has_value()) << "round " << round;
        EXPECT_EQ(opened->payload, payload);
        EXPECT_FALSE(receiver.open(*sealed).has_value());
        history.push_back(*sealed);
    }

    for (std::size_t round = 0; round < 1000; ++round) {
        std::string junk = rng.blob(96);
        EXPECT_FALSE(receiver.open(junk).has_value());
    }

    auto tail = sender.seal(MessageType::Ping, "tail");
    ASSERT_TRUE(tail.has_value());
    auto openedTail = receiver.open(*tail);
    ASSERT_TRUE(openedTail.has_value());
    EXPECT_EQ(openedTail->type, MessageType::Ping);
    EXPECT_EQ(openedTail->payload, "tail");
}

TEST(SyncFuzzTest, SnapshotManifestAndMerkleProofsRejectTampering) {
    using namespace LOICollection::data::sync;
    using namespace sync_fuzz_support;

    FuzzRandom random(0x2E75D913ull);
    auto identity = SyncCrypto::generateIdentity(random);
    auto otherIdentity = SyncCrypto::generateIdentity(random);

    auto manifest = makeManifest();
    signSnapshotManifest(manifest, identity);
    EXPECT_TRUE(verifySnapshotManifest(manifest, identity.publicKey));
    EXPECT_FALSE(verifySnapshotManifest(manifest, otherIdentity.publicKey));

    auto tampered = manifest;
    tampered.dataset += "x";
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.origin += 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.generation += 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.watermarkSeq += 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.pageCount += 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.totalBytes += 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.root[0] ^= 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));
    tampered = manifest;
    tampered.signature[0] ^= 1;
    EXPECT_FALSE(verifySnapshotManifest(tampered, identity.publicKey));

    SplitMix64 rng(0xA1B2C3D5ull);
    for (std::size_t round = 0; round < 500; ++round) {
        auto modified = manifest;
        switch (rng.below(8)) {
            case 0:
                modified.dataset.push_back('x');
                break;
            case 1:
                modified.origin += 1;
                break;
            case 2:
                modified.generation += 1;
                break;
            case 3:
                modified.watermarkSeq += 1;
                break;
            case 4:
                modified.pageCount += 1;
                break;
            case 5:
                modified.totalBytes += 1;
                break;
            case 6:
                modified.root[rng.below(32)] ^= static_cast<std::uint8_t>(1 + rng.below(255));
                break;
            default:
                modified.signature[rng.below(64)] ^= static_cast<std::uint8_t>(1 + rng.below(255));
                break;
        }
        EXPECT_FALSE(verifySnapshotManifest(modified, identity.publicKey));
    }

    constexpr std::array<std::size_t, 10> counts{ 1, 2, 3, 4, 5, 7, 8, 9, 16, 33 };
    for (std::size_t count : counts) {
        std::vector<std::array<std::uint8_t, 32>> leaves;
        leaves.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
            leaves.push_back(batchLeafHash(
                "leaf-" + std::to_string(count) + "-" + std::to_string(index)
            ));
        auto root = batchMerkleRoot(leaves);
        for (std::size_t index = 0; index < count; ++index) {
            auto proof = batchMerkleProof(leaves, index);
            EXPECT_TRUE(verifyBatchProof(root, leaves[index], index, count, proof));
            auto badLeaf = leaves[index];
            badLeaf[0] ^= 1;
            EXPECT_FALSE(verifyBatchProof(root, badLeaf, index, count, proof));
            auto badRoot = root;
            badRoot[0] ^= 1;
            EXPECT_FALSE(verifyBatchProof(badRoot, leaves[index], index, count, proof));
            if (!proof.empty()) {
                auto badProof = proof;
                badProof[0][0] ^= 1;
                EXPECT_FALSE(verifyBatchProof(root, leaves[index], index, count, badProof));
            }
            if (count > 1) {
                EXPECT_FALSE(verifyBatchProof(
                    root, leaves[index], (index + 1) % count, count, proof
                ));
            }
        }
        EXPECT_FALSE(verifyBatchProof(root, leaves[0], count, count, batchMerkleProof(leaves, 0)));
    }

    for (std::size_t round = 0; round < 2000; ++round) {
        std::array<std::uint8_t, 32> root{};
        std::array<std::uint8_t, 32> leaf{};
        for (std::size_t i = 0; i < 32; ++i) {
            root[i] = static_cast<std::uint8_t>(rng.next());
            leaf[i] = static_cast<std::uint8_t>(rng.next());
        }
        const std::size_t leafCount = rng.below(kMaxBatchLeaves + 4);
        const std::size_t index = rng.below(kMaxBatchLeaves + 2);
        const std::size_t proofLength = rng.below(12);
        std::vector<std::array<std::uint8_t, 32>> proof(proofLength);
        for (auto& node : proof)
            for (std::size_t i = 0; i < 32; ++i)
                node[i] = static_cast<std::uint8_t>(rng.next());
        auto accepted = verifyBatchProof(root, leaf, index, leafCount, proof);
        if (leafCount == 0 || leafCount > kMaxBatchLeaves || index >= leafCount
            || proofLength > kMaxMerkleDepth) {
            EXPECT_FALSE(accepted);
        }
    }
}
