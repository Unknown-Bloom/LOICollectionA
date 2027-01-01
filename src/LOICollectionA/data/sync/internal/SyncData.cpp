#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
    std::size_t changeSetApproxBytes(ChangeSet const& changeSet) {
        std::size_t bytes = 64;
        for (auto const& row : changeSet.rows)
            bytes += approximateRowBytes(row);
        return bytes;
    }

    SyncData::SyncData(SyncCore& core) : mCore(core) {}

    void SyncData::bind(SyncLink& link, SyncControl& control) {
        this->mLink = &link;
        this->mControl = &control;
    }

    void SyncData::markDirtyDataset(std::string_view name) {
        std::lock_guard lock(this->mDirtyMutex);
        this->mDirtyDatasets.emplace(name);
    }

    void SyncData::markDirtyConnection(NodeId id) {
        std::lock_guard lock(this->mDirtyMutex);
        this->mDirtyConnections.insert(id);
    }

    void SyncData::onLocalChange(std::string_view dataset, ChangeSet const& changeSet) {
        (void)changeSet;
        this->markDirtyDataset(dataset);
        this->mCore.notify();
    }

    void SyncData::sendSchemas(std::shared_ptr<Connection> const& conn) {
        SyncMessage message;
        message.nodeId = this->mCore.config.nodeId;
        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            for (auto const& [name, schema] : this->mCore.runtime.tableList(dataset->name))
                message.schemas.push_back(schema);
        }
        if (!message.schemas.empty())
            this->mLink->sendMessage(conn, MessageType::SchemaList, message);
    }

    void SyncData::sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        SyncMessage message;
        message.dataset = dataset.name;
        message.nodeId = this->mCore.config.nodeId;
        this->mControl->stamp(message);

        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;

        auto applied = src->listApplied(dataset);
        if (applied.has_value())
            message.applied = std::move(*applied);

        auto extents = src->journalExtents(dataset);
        if (extents.has_value()) {
            message.extents.reserve(extents->size());
            for (auto const& extent : extents.value()) {
                VectorExtent item;
                item.origin = extent.origin;
                item.minSeq = extent.minSeq;
                item.maxSeq = extent.maxSeq;
                item.floorSeq = extent.floorSeq;
                item.hasData = extent.maxSeq != 0 || extent.floorSeq != 0;
                message.extents.push_back(item);
            }
        }

        this->mLink->sendMessage(conn, MessageType::Vectors, std::move(message));
    }

    void SyncData::sendAllVectors(std::shared_ptr<Connection> const& conn) {
        for (auto dataset : this->mCore.runtime.datasets())
            if (dataset)
                this->sendVectors(conn, *dataset);
    }

    void SyncData::sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        SyncMessage message;
        message.dataset = dataset.name;
        message.nodeId = this->mCore.config.nodeId;
        this->mControl->stamp(message);
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;
        auto applied = src->listApplied(dataset);
        if (applied.has_value())
            message.applied = std::move(*applied);
        this->mLink->sendMessage(conn, MessageType::Ack, std::move(message));
    }

    void SyncData::handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        for (auto const& schema : message.schemas) {
            if (schema.dataset.empty() || schema.name.empty())
                continue;
            if (!this->mCore.config.hasDataset(schema.dataset))
                continue;

            auto local = this->mCore.runtime.findTableSchema(schema.dataset, schema.name);
            if (local.has_value()) {
                if (local->fingerprint() != schema.fingerprint()) {
                    {
                        std::lock_guard lock(conn->dataMutex);
                        conn->blockedDatasets.insert(schema.dataset);
                    }
                    this->mCore.runtime.logError(
                        "DatabaseSync schema mismatch for " + schema.dataset + "." + schema.name
                        + " from node " + std::to_string(conn->nodeId) + ", dataset rejected"
                    );
                    return;
                }
                continue;
            }

            auto dataset = this->mCore.runtime.dataset(schema.dataset);
            if (!dataset || !dataset->store || dataset->kind != "sqlite")
                continue;
            auto written = journal::writeSchema(*dataset->store, schema);
            if (!written.has_value())
                this->mCore.runtime.logWarn(
                    "DatabaseSync failed to store remote schema " + schema.dataset + "."
                    + schema.name + ": " + written.error().message()
                );
        }
    }

    void SyncData::handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || !this->mCore.config.hasDataset(message.dataset))
            return;
        {
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            applied.clear();
            for (auto const& [origin, seq] : message.applied)
                if (this->mCore.isAllowedNode(origin))
                    applied[origin] = seq;
            auto& extents = conn->peerExtents[message.dataset];
            extents.clear();
            for (auto const& extent : message.extents)
                if (this->mCore.isAllowedNode(extent.origin))
                    extents.push_back(extent);
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : applied) {
                auto it = sent.find(origin);
                if (it != sent.end() && it->second <= seq)
                    sent.erase(it);
            }
        }
        this->markDirtyConnection(conn->nodeId);
    }

    void SyncData::handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || !this->mCore.config.hasDataset(message.dataset))
            return;
        {
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            for (auto const& [origin, seq] : message.applied)
                if (this->mCore.isAllowedNode(origin))
                    applied[origin] = seq;
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : applied) {
                auto it = sent.find(origin);
                if (it != sent.end() && it->second <= seq)
                    sent.erase(it);
            }
        }
        this->markDirtyConnection(conn->nodeId);
    }

    void SyncData::handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        {
            std::lock_guard lock(conn->dataMutex);
            if (conn->blockedDatasets.contains(message.dataset))
                return;
        }

        for (auto const& changeSet : message.changeSets)
            this->ingestChangeSet(conn, *dataset, changeSet);
        this->sendAck(conn, *dataset);
    }

    void SyncData::ingestChangeSet(
        std::shared_ptr<Connection> const& conn, DatasetState& dataset, ChangeSet const& changeSet
    ) {
        if (changeSet.origin == 0 || changeSet.seq == 0)
            return;
        if (changeSet.origin == this->mCore.config.nodeId)
            return;
        if (!this->mCore.config.findNode(changeSet.origin)) {
            this->mCore.warnThrottled(
                "origin:" + std::to_string(changeSet.origin),
                "DatabaseSync rejected changeset from unauthorized origin "
                + std::to_string(changeSet.origin)
            );
            return;
        }
        auto publicKey = this->mCore.publicKeyFor(changeSet.origin);
        if (!publicKey.has_value()) {
            this->mCore.warnThrottled(
                "origin-key:" + std::to_string(changeSet.origin),
                "DatabaseSync dropped changeset without pinned key for origin "
                + std::to_string(changeSet.origin)
            );
            return;
        }
        if (!verifyChangeSetSignature(dataset.name, changeSet, *publicKey)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "origin-sig:" + std::to_string(conn->nodeId) + ":" + std::to_string(changeSet.origin),
                "DatabaseSync rejected changeset with invalid signature from node "
                + std::to_string(conn->nodeId) + " claiming origin "
                + std::to_string(changeSet.origin)
            );
            return;
        }
        auto nowMs = HlcClock::nowMilliseconds();
        if (this->mCore.wallAhead(changeSet.hlc.wall, nowMs)
            || !this->mCore.validChangeSetRows(changeSet, nowMs)) {
            this->mCore.warnThrottled(
                "origin-hlc:" + std::to_string(changeSet.origin),
                "DatabaseSync rejected changeset with invalid ownership or future HLC from origin "
                + std::to_string(changeSet.origin)
            );
            return;
        }
        this->mCore.runtime.recordApplyLagMs(
            nowMs > changeSet.hlc.wall ? nowMs - changeSet.hlc.wall : 0
        );

        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;

        bool appliedNow = false;
        std::optional<SyncMessage> request;
        {
            std::lock_guard applyLock(this->mApplyMutex);
            auto applied = src->readApplied(dataset, changeSet.origin);
            if (!applied.has_value())
                return;
            Seq current = applied.value();
            if (changeSet.seq <= current)
                return;

            if (changeSet.seq == current + 1) {
                auto result = src->applyBatch(dataset, changeSet, true, true);
                if (!result.has_value()) {
                    this->mCore.runtime.logWarn(
                        "DatabaseSync apply failed for " + dataset.name + " origin "
                        + std::to_string(changeSet.origin) + " seq " + std::to_string(changeSet.seq)
                        + ": " + result.error().message()
                    );
                    return;
                }
                this->drainPending(dataset, changeSet.origin, changeSet.seq);
                appliedNow = true;
            } else {
                auto& pending = this->mPending[dataset.name][changeSet.origin];
                pending.insert_or_assign(changeSet.seq, changeSet);
                while (pending.size() > kMaxPendingPerOrigin)
                    pending.erase(std::prev(pending.end()));

                SyncMessage pendingRequest;
                pendingRequest.dataset = dataset.name;
                pendingRequest.origin = changeSet.origin;
                pendingRequest.fromSeq = current + 1;
                pendingRequest.toSeq = changeSet.seq - 1;
                pendingRequest.nodeId = this->mCore.config.nodeId;
                request = std::move(pendingRequest);
            }
        }
        if (appliedNow) {
            this->markDirtyDataset(dataset.name);
            this->mCore.notify();
        }
        if (request.has_value()) {
            this->mControl->stamp(*request);
            this->mLink->sendMessage(conn, MessageType::RequestRange, *request);
        }
    }

    bool SyncData::drainPending(DatasetState& dataset, OriginId origin, Seq fromSeq) {
        auto datasetIt = this->mPending.find(dataset.name);
        if (datasetIt == this->mPending.end())
            return false;
        auto originIt = datasetIt->second.find(origin);
        if (originIt == datasetIt->second.end())
            return false;

        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return false;
        auto applied = src->readApplied(dataset, origin);
        if (!applied.has_value())
            return false;
        Seq current = std::max(applied.value(), fromSeq);
        auto& map = originIt->second;
        bool appliedAny = false;
        while (true) {
            auto next = map.find(current + 1);
            if (next == map.end())
                break;
            ChangeSet ready = std::move(next->second);
            map.erase(next);
            auto result = src->applyBatch(dataset, ready, true, true);
            if (!result.has_value())
                break;
            current = ready.seq;
            appliedAny = true;
        }
        return appliedAny;
    }

    void SyncData::handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || message.origin == 0)
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;

        Seq from = message.fromSeq;
        Seq to = message.toSeq >= from ? message.toSeq : from;
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        Seq floorSeq = 0;
        auto extents = src->journalExtents(*dataset);
        if (extents.has_value()) {
            for (auto const& extent : extents.value())
                if (extent.origin == message.origin) {
                    floorSeq = extent.floorSeq;
                    break;
                }
        }
        if (floorSeq > 0 && from <= floorSeq) {
            SyncMessage gap;
            gap.dataset = dataset->name;
            gap.nodeId = this->mCore.config.nodeId;
            gap.origin = message.origin;
            gap.text = "requested range is below compaction floor";
            this->mControl->stamp(gap);
            this->mLink->sendMessage(conn, MessageType::Error, gap);
            this->sendVectors(conn, *dataset);
            return;
        }
        auto changes = src->readJournal(*dataset, message.origin, from, to, 128);
        if (!changes.has_value()) {
            this->mCore.runtime.logWarn("DatabaseSync read journal failed: " + changes.error().message());
            return;
        }
        if (changes->empty()) {
            this->sendVectors(conn, *dataset);
            return;
        }

        SyncMessage batch;
        batch.dataset = dataset->name;
        batch.nodeId = this->mCore.config.nodeId;
        this->mControl->stamp(batch);
        batch.changeSets = std::move(*changes);
        this->mLink->sendMessage(conn, MessageType::ChangeBatch, std::move(batch));
    }

    std::uint64_t SyncData::newSnapshotToken() const {
        auto nonce = SyncCrypto::randomNonce();
        std::uint64_t token = 0;
        std::memcpy(&token, nonce.data(), sizeof(token));
        return token == 0 ? 1 : token;
    }

    void SyncData::handleSnapshotRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset) {
            SyncMessage error;
            error.dataset = message.dataset;
            error.nodeId = this->mCore.config.nodeId;
            error.text = "dataset not mounted";
            this->mLink->sendMessage(conn, MessageType::Error, error);
            return;
        }

        {
            std::lock_guard lock(conn->dataMutex);
            auto now = steadyMs();
            auto it = conn->lastSnapshotServe.find(message.dataset);
            if (it != conn->lastSnapshotServe.end() && now - it->second < 2000) {
                this->mCore.runtime.recordRateLimited();
                this->mCore.runtime.logWarn(
                    "DatabaseSync throttled snapshot request from node " + std::to_string(conn->nodeId)
                );
                return;
            }
            conn->lastSnapshotServe[message.dataset] = now;
        }

        if (message.origin != this->mCore.config.nodeId) {
            SyncMessage error;
            error.dataset = message.dataset;
            error.nodeId = this->mCore.config.nodeId;
            error.text = "snapshot origin mismatch";
            this->mLink->sendMessage(conn, MessageType::Error, error);
            return;
        }

        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;

        std::vector<std::pair<OriginId, Seq>> appliedAtStart;
        std::vector<ChangeSet> proofs;
        Seq appliedSelf = 0;
        auto appliedSnapshot = src->listApplied(*dataset);
        if (appliedSnapshot.has_value()) {
            for (auto const& [origin, seq] : appliedSnapshot.value())
                if (origin == this->mCore.config.nodeId && seq > appliedSelf)
                    appliedSelf = seq;
        }

        std::optional<CompactionFloor> ownFloor;
        auto extents = src->journalExtents(*dataset);
        if (extents.has_value()) {
            for (auto const& extent : extents.value()) {
                if (extent.origin != this->mCore.config.nodeId || extent.floorSeq == 0)
                    continue;
                ownFloor = CompactionFloor{ extent.origin, extent.floorSeq, extent.floorHlc };
                break;
            }
        }
        if (ownFloor.has_value()) {
            Seq watermark = std::max(appliedSelf, ownFloor->seq);
            appliedAtStart.emplace_back(this->mCore.config.nodeId, watermark);
            ChangeSet proof;
            proof.origin = this->mCore.config.nodeId;
            proof.seq = ownFloor->seq;
            proof.hlc = ownFloor->hlc;
            signChangeSet(dataset->name, proof, this->mCore.identity);
            proofs.push_back(std::move(proof));
        }

        auto token = this->newSnapshotToken();
        SyncMessage begin;
        begin.dataset = dataset->name;
        begin.nodeId = this->mCore.config.nodeId;
        begin.origin = this->mCore.config.nodeId;
        begin.valueA = token;
        begin.hlc = this->mCore.runtime.nextHlc(dataset->name);
        this->mControl->stamp(begin);
        this->mLink->sendMessage(conn, MessageType::SnapshotBegin, begin);
        this->mCore.runtime.logInfo(
            "DatabaseSync sending snapshot for dataset '" + dataset->name
            + "' to node " + std::to_string(conn->nodeId)
        );

        std::string afterKey;
        for (;;) {
            auto page = src->snapshotPage(
                *dataset, this->mCore.config.nodeId, afterKey, kSnapshotPageSize
            );
            if (!page.has_value()) {
                this->mCore.runtime.logWarn(
                    "DatabaseSync snapshot for '" + dataset->name + "' failed: "
                    + page.error().message()
                );
                return;
            }
            auto& rows = page.value().rows;
            if (rows.empty())
                break;
            std::size_t offset = 0;
            while (offset < rows.size()) {
                ChangeSet chunk;
                chunk.origin = this->mCore.config.nodeId;
                chunk.seq = 0;
                chunk.hlc = this->mCore.runtime.nextHlc(dataset->name);
                std::size_t bytes = 0;
                while (offset < rows.size()
                       && chunk.rows.size() < kSnapshotRowsPerChunk
                       && bytes < kSnapshotChunkBytes) {
                    bytes += approximateRowBytes(rows[offset]);
                    chunk.rows.push_back(std::move(rows[offset]));
                    ++offset;
                }
                this->mCore.runtime.recordSnapshotRowsSent(chunk.rows.size());
                signChangeSet(dataset->name, chunk, this->mCore.identity);

                SyncMessage chunkMessage;
                chunkMessage.dataset = dataset->name;
                chunkMessage.nodeId = this->mCore.config.nodeId;
                chunkMessage.origin = this->mCore.config.nodeId;
                chunkMessage.valueA = token;
                this->mControl->stamp(chunkMessage);
                chunkMessage.changeSets.push_back(std::move(chunk));
                this->mLink->sendMessage(conn, MessageType::SnapshotChunk, std::move(chunkMessage));
            }
            if (rows.size() < kSnapshotPageSize)
                break;
            if (page.value().nextKey.empty())
                break;
            afterKey = page.value().nextKey;
        }

        SyncMessage end;
        end.dataset = dataset->name;
        end.nodeId = this->mCore.config.nodeId;
        end.origin = this->mCore.config.nodeId;
        end.valueA = token;
        this->mControl->stamp(end);
        end.applied = std::move(appliedAtStart);
        end.changeSets = std::move(proofs);
        this->mLink->sendMessage(conn, MessageType::SnapshotEnd, std::move(end));
    }

    void SyncData::handleSnapshotBegin(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || message.valueA == 0 || message.origin != conn->nodeId)
            return;
        bool rejected = false;
        {
            std::lock_guard lock(conn->dataMutex);
            auto it = conn->snapshots.find(message.dataset);
            if (it == conn->snapshots.end() || !it->second.awaitingBegin
                || it->second.origin != message.origin) {
                rejected = true;
            } else {
                it->second.token = message.valueA;
                it->second.awaitingBegin = false;
                it->second.receiving = true;
                it->second.updatedAt = steadyMs();
            }
        }
        if (rejected)
            this->mCore.warnThrottled(
                "snap-begin:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected unsolicited snapshot begin from node "
                + std::to_string(conn->nodeId)
            );
    }

    bool SyncData::validSnapshotChunk(
        std::shared_ptr<Connection> const& conn, SyncMessage const& message, std::int64_t nowMs
    ) const {
        if (message.changeSets.empty())
            return false;
        for (auto const& changeSet : message.changeSets) {
            if (changeSet.origin != conn->nodeId || changeSet.seq != 0)
                return false;
            if (!this->mCore.hlcWithinWindow(changeSet.hlc, nowMs))
                return false;
            if (!this->mCore.validChangeSetRows(changeSet, nowMs))
                return false;
            for (auto const& row : changeSet.rows) {
                if (row.origin != conn->nodeId)
                    return false;
                if (row.kind == ChangeKind::Upsert
                    && (row.cells.empty() || row.versions.size() != row.cells.size()))
                    return false;
            }
        }
        return true;
    }

    void SyncData::handleSnapshotChunk(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty())
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;

        bool rejected = false;
        {
            std::lock_guard lock(conn->dataMutex);
            auto it = conn->snapshots.find(message.dataset);
            if (it == conn->snapshots.end() || !it->second.receiving
                || it->second.token == 0 || it->second.token != message.valueA
                || it->second.origin != conn->nodeId || message.origin != conn->nodeId) {
                rejected = true;
            } else {
                it->second.updatedAt = steadyMs();
            }
        }
        if (rejected) {
            this->mCore.warnThrottled(
                "snap-chunk:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected snapshot chunk without active session from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (!this->validSnapshotChunk(conn, message, HlcClock::nowMilliseconds())) {
            this->mCore.warnThrottled(
                "snap-chunk-data:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected snapshot chunk with invalid origin or version from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        auto publicKey = this->mCore.publicKeyFor(conn->nodeId);
        if (!publicKey.has_value()) {
            this->mCore.warnThrottled(
                "snap-chunk-key:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected snapshot chunk without pinned key for node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        for (auto const& changeSet : message.changeSets) {
            if (!verifyChangeSetSignature(dataset->name, changeSet, *publicKey)) {
                this->mCore.runtime.recordVerifyFailure();
                this->mCore.warnThrottled(
                    "snap-chunk-sign:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected snapshot chunk with invalid signature from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
        }
        std::uint64_t receivedRows = 0;
        for (auto const& changeSet : message.changeSets)
            receivedRows += changeSet.rows.size();

        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        std::lock_guard applyLock(this->mApplyMutex);
        for (auto const& changeSet : message.changeSets) {
            auto result = src->applyBatch(*dataset, changeSet, false, false);
            if (!result.has_value())
                this->mCore.warnThrottled(
                    "snap-apply:" + std::to_string(conn->nodeId),
                    "DatabaseSync snapshot chunk apply failed for " + dataset->name + ": "
                    + result.error().message()
                );
        }
        this->mCore.runtime.recordSnapshotRowsReceived(receivedRows);
    }

    void SyncData::handleSnapshotEnd(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty())
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;

        bool rejected = false;
        {
            std::lock_guard lock(conn->dataMutex);
            auto it = conn->snapshots.find(message.dataset);
            if (it == conn->snapshots.end() || !it->second.receiving
                || it->second.token == 0 || it->second.token != message.valueA
                || it->second.origin != conn->nodeId || message.origin != conn->nodeId) {
                rejected = true;
            } else {
                it->second.receiving = false;
                it->second.updatedAt = steadyMs();
            }
        }
        if (rejected) {
            this->mCore.warnThrottled(
                "snap-end:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected snapshot end without active session from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }

        std::map<OriginId, Seq> wanted;
        for (auto const& [origin, seq] : message.applied) {
            if (origin == 0 || origin != conn->nodeId || seq == 0)
                continue;
            if (!this->mCore.isAllowedNode(origin))
                continue;
            auto it = wanted.find(origin);
            if (it == wanted.end() || it->second < seq)
                wanted[origin] = seq;
        }
        std::map<OriginId, ChangeSet> proofs;
        auto nowMs = HlcClock::nowMilliseconds();
        for (auto const& candidate : message.changeSets) {
            if (candidate.origin != conn->nodeId)
                continue;
            auto wantedIt = wanted.find(candidate.origin);
            if (wantedIt == wanted.end() || candidate.seq == 0 || candidate.seq > wantedIt->second)
                continue;
            if (this->mCore.wallAhead(candidate.hlc.wall, nowMs)
                || !this->mCore.validChangeSetRows(candidate, nowMs))
                continue;
            auto publicKey = this->mCore.publicKeyFor(candidate.origin);
            if (!publicKey.has_value() || !verifyChangeSetSignature(dataset->name, candidate, *publicKey)) {
                if (publicKey.has_value())
                    this->mCore.runtime.recordVerifyFailure();
                continue;
            }
            auto existing = proofs.find(candidate.origin);
            if (existing == proofs.end() || existing->second.seq < candidate.seq)
                proofs[candidate.origin] = candidate;
        }
        if (proofs.size() < wanted.size()) {
            this->mCore.warnThrottled(
                "snap-end-proof:" + std::to_string(conn->nodeId),
                "DatabaseSync ignored snapshot end watermark without origin proof from node "
                + std::to_string(conn->nodeId)
            );
        }
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;

        {
            std::lock_guard applyLock(this->mApplyMutex);
            std::vector<std::pair<OriginId, Seq>> accepted;
            accepted.reserve(proofs.size());
            for (auto const& [origin, proof] : proofs)
                accepted.emplace_back(origin, proof.seq);
            if (!accepted.empty()) {
                ApplyGuard guard;
                auto written = src->writeAppliedBatch(*dataset, accepted);
                if (!written.has_value()) {
                    this->mCore.warnThrottled(
                        "snap-finalize:" + std::to_string(conn->nodeId),
                        "DatabaseSync snapshot finalize failed: " + written.error().message()
                    );
                    return;
                }
            }

            Seq proofWatermark = 0;
            for (auto const& [origin, seq] : accepted)
                if (origin == conn->nodeId && seq > proofWatermark)
                    proofWatermark = seq;
            if (proofWatermark > 0) {
                auto pendingIt = this->mPending.find(dataset->name);
                if (pendingIt != this->mPending.end()) {
                    auto originIt = pendingIt->second.find(conn->nodeId);
                    if (originIt != pendingIt->second.end()) {
                        auto& pending = originIt->second;
                        for (auto it = pending.begin(); it != pending.end();) {
                            if (it->first <= proofWatermark)
                                it = pending.erase(it);
                            else
                                ++it;
                        }
                        if (pending.empty())
                            pendingIt->second.erase(originIt);
                    }
                }
            }
            bumpTypedTableRevision();
        }

        this->mCore.runtime.logInfo(
            "DatabaseSync snapshot for dataset '" + dataset->name
            + "' completed from node " + std::to_string(conn->nodeId)
        );
        this->markDirtyDataset(dataset->name);
        this->sendVectors(conn, *dataset);
    }

    void SyncData::requestSnapshotFor(std::string const& datasetName, OriginId origin, std::int64_t now) {
        auto target = this->mLink->connectionFor(origin);
        if (!target || !target->alive || !target->ready)
            return;
        {
            std::lock_guard lock(target->dataMutex);
            auto& session = target->snapshots[datasetName];
            if ((session.awaitingBegin || session.receiving)
                && session.origin == origin && now - session.updatedAt < kSnapshotSessionMs)
                return;
            auto& last = target->lastSnapshotRequest[datasetName];
            if (last != 0 && now - last < 5000)
                return;
            last = now;
            session = Connection::SnapshotSession{};
            session.origin = origin;
            session.awaitingBegin = true;
            session.updatedAt = now;
        }

        SyncMessage request;
        request.dataset = datasetName;
        request.nodeId = this->mCore.config.nodeId;
        request.origin = origin;
        this->mControl->stamp(request);
        this->mLink->sendMessage(target, MessageType::SnapshotRequest, request);
    }

    void SyncData::pushDelta(
        std::shared_ptr<Connection> const& conn, DatasetState& dataset,
        std::vector<JournalExtent> const& extents
    ) {
        {
            std::lock_guard lock(conn->dataMutex);
            if (conn->blockedDatasets.contains(dataset.name))
                return;
        }

        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;

        std::vector<std::tuple<OriginId, Seq, Seq>> ranges;
        std::vector<OriginId> snapshotOrigins;
        {
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[dataset.name];
            auto& sent = conn->sentMax[dataset.name];
            for (auto const& extent : extents) {
                if (extent.origin == conn->nodeId)
                    continue;
                Seq peer = 0;
                if (auto it = applied.find(extent.origin); it != applied.end())
                    peer = it->second;

                if (extent.floorSeq > 0 && peer < extent.floorSeq) {
                    if (std::find(snapshotOrigins.begin(), snapshotOrigins.end(), extent.origin)
                        == snapshotOrigins.end())
                        snapshotOrigins.push_back(extent.origin);
                    continue;
                }
                if (extent.maxSeq == 0)
                    continue;
                Seq from = std::max(extent.minSeq == 0 ? Seq{ 1 } : extent.minSeq, peer + 1);
                if (auto it = sent.find(extent.origin); it != sent.end() && it->second >= from)
                    from = it->second + 1;
                if (from > extent.maxSeq)
                    continue;

                Seq to = std::min<Seq>(extent.maxSeq, from + kChangeBatchRows - 1);
                sent[extent.origin] = to;
                ranges.emplace_back(extent.origin, from, to);
            }
        }
        auto now = steadyMs();
        for (OriginId origin : snapshotOrigins)
            this->requestSnapshotFor(dataset.name, origin, now);

        for (auto const& [origin, from, to] : ranges) {
            auto changes = src->readJournal(dataset, origin, from, to, kChangeBatchRows);
            if (!changes.has_value() || changes->empty()) {
                std::lock_guard lock(conn->dataMutex);
                auto& sent = conn->sentMax[dataset.name];
                if (auto it = sent.find(origin); it != sent.end() && it->second >= from)
                    it->second = from > 0 ? from - 1 : 0;
                if (!changes.has_value())
                    this->mCore.runtime.logWarn("DatabaseSync journal read failed: " + changes.error().message());
                continue;
            }

            auto budget = this->mCore.config.transport.batchBytes;
            if (budget > 0 && changes->size() > 1) {
                std::size_t total = 0;
                std::size_t keep = 0;
                for (; keep < changes->size(); ++keep) {
                    auto bytes = changeSetApproxBytes((*changes)[keep]);
                    if (keep > 0 && total + bytes > static_cast<std::size_t>(budget))
                        break;
                    total += bytes;
                }
                if (keep < changes->size())
                    changes->resize(keep);
            }
            if (changes->empty()) {
                std::lock_guard lock(conn->dataMutex);
                auto& sent = conn->sentMax[dataset.name];
                if (auto it = sent.find(origin); it != sent.end() && it->second >= from)
                    it->second = from > 0 ? from - 1 : 0;
                continue;
            }
            Seq lastSeq = changes->back().seq;
            {
                std::lock_guard lock(conn->dataMutex);
                auto& sent = conn->sentMax[dataset.name];
                if (auto it = sent.find(origin); it != sent.end() && it->second > lastSeq)
                    it->second = lastSeq;
            }

            SyncMessage batch;
            batch.dataset = dataset.name;
            batch.nodeId = this->mCore.config.nodeId;
            this->mControl->stamp(batch);
            batch.changeSets = std::move(*changes);
            this->mLink->sendMessage(conn, MessageType::ChangeBatch, std::move(batch));
        }
    }

    void SyncData::checkSnapshotNeed(DatasetState& dataset, std::int64_t now) {
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;

        std::vector<std::tuple<OriginId, Seq, Seq, Seq>> peers;
        for (auto const& conn : this->mLink->connectionSnapshot()) {
            if (!conn || !conn->alive || !conn->ready)
                continue;
            std::lock_guard lock(conn->dataMutex);
            auto it = conn->peerExtents.find(dataset.name);
            if (it == conn->peerExtents.end())
                continue;
            for (auto const& extent : it->second) {
                if (!extent.hasData || (extent.maxSeq == 0 && extent.floorSeq == 0))
                    continue;
                if (extent.origin == 0 || extent.origin == this->mCore.config.nodeId)
                    continue;
                if (!this->mCore.isAllowedNode(extent.origin))
                    continue;
                peers.emplace_back(extent.origin, extent.minSeq, extent.maxSeq, extent.floorSeq);
            }
        }
        if (peers.empty())
            return;

        auto appliedList = src->listApplied(dataset);
        if (!appliedList.has_value())
            return;
        std::unordered_map<OriginId, Seq> applied;
        for (auto const& [origin, seq] : appliedList.value())
            applied[origin] = seq;

        std::vector<OriginId> missing;
        for (auto const& [origin, minSeq, maxSeq, floorSeq] : peers) {
            Seq ours = 0;
            if (auto it = applied.find(origin); it != applied.end())
                ours = it->second;
            bool gap = false;
            if (floorSeq > 0 && ours < floorSeq)
                gap = true;
            else if (maxSeq > ours && minSeq > ours + 1)
                gap = true;
            if (!gap)
                continue;
            if (std::find(missing.begin(), missing.end(), origin) == missing.end())
                missing.push_back(origin);
        }

        for (OriginId origin : missing)
            this->requestSnapshotFor(dataset.name, origin, now);
    }

    void SyncData::dataTick(std::int64_t now, bool periodic) {
        NodeId parentId = 0;
        NodeId backupId = 0;
        std::unordered_set<NodeId> children;
        this->mControl->neighborNodes(parentId, backupId, children);

        std::unordered_set<NodeId> neighbors = children;
        if (parentId != 0)
            neighbors.insert(parentId);

        auto conns = this->mLink->connectionSnapshot();
        std::unordered_map<NodeId, std::shared_ptr<Connection>> byNode;
        for (auto const& conn : conns)
            if (conn && conn->alive && conn->ready)
                byNode[conn->nodeId] = conn;

        if (parentId != 0 && !byNode.contains(parentId) && backupId != 0)
            neighbors.insert(backupId);

        std::vector<std::shared_ptr<Connection>> targets;
        for (NodeId id : neighbors) {
            auto it = byNode.find(id);
            if (it != byNode.end() && it->second && it->second->alive && it->second->ready)
                targets.push_back(it->second);
        }

        std::unordered_set<NodeId> dirtyConns;
        std::unordered_set<std::string> dirtySets;
        {
            std::lock_guard lock(this->mDirtyMutex);
            dirtyConns.swap(this->mDirtyConnections);
            dirtySets.swap(this->mDirtyDatasets);
        }

        std::unordered_set<std::string> processed;
        auto keyOf = [](NodeId node, std::string const& dataset) {
            return std::to_string(node) + "\x1f" + dataset;
        };

        auto loadExtents = [&](DatasetState& dataset) {
            std::vector<JournalExtent> extents;
            if (auto src = this->mCore.sourceFor(dataset)) {
                auto loaded = src->journalExtents(dataset);
                if (loaded.has_value())
                    extents = std::move(*loaded);
            }
            return extents;
        };

        if (periodic) {
            for (auto dataset : this->mCore.runtime.datasets()) {
                if (!dataset)
                    continue;
                auto extents = loadExtents(*dataset);
                for (auto const& conn : targets) {
                    bool sendVector = false;
                    {
                        std::lock_guard lock(conn->dataMutex);
                        auto& last = conn->lastVectorSent[dataset->name];
                        if (now - last >= kVectorIntervalMs) {
                            last = now;
                            sendVector = true;
                        }
                    }
                    if (sendVector)
                        this->sendVectors(conn, *dataset);
                    if (!extents.empty()) {
                        processed.insert(keyOf(conn->nodeId, dataset->name));
                        this->pushDelta(conn, *dataset, extents);
                    }
                }
                this->checkSnapshotNeed(*dataset, now);
            }
        }

        for (auto const& name : dirtySets) {
            auto dataset = this->mCore.runtime.dataset(name);
            if (!dataset)
                continue;
            auto extents = loadExtents(*dataset);
            if (extents.empty())
                continue;
            for (auto const& conn : targets) {
                auto key = keyOf(conn->nodeId, name);
                if (!processed.insert(key).second)
                    continue;
                this->pushDelta(conn, *dataset, extents);
            }
        }

        for (NodeId node : dirtyConns) {
            auto it = byNode.find(node);
            if (it == byNode.end())
                continue;
            auto const& conn = it->second;
            for (auto dataset : this->mCore.runtime.datasets()) {
                if (!dataset)
                    continue;
                auto key = keyOf(node, dataset->name);
                if (!processed.insert(key).second)
                    continue;
                auto extents = loadExtents(*dataset);
                if (!extents.empty())
                    this->pushDelta(conn, *dataset, extents);
            }
        }
    }

    void SyncData::trimJournals(std::int64_t now) {
        if (!this->mControl->isLeader())
            return;

        auto wallNow = HlcClock::nowMilliseconds();
        auto conns = this->mLink->connectionSnapshot();
        std::unordered_map<NodeId, std::shared_ptr<Connection>> byNode;
        for (auto const& conn : conns)
            if (conn && conn->alive && conn->ready)
                byNode[conn->nodeId] = conn;
        this->mControl->recordOnlineConnections(conns, now);
        auto lastOnline = this->mControl->lastOnlineSnapshot();
        auto startedAt = this->mControl->startedAt();

        std::int64_t graceMs = this->mCore.config.journal.offlineGraceMinutes > 0
            ? static_cast<std::int64_t>(this->mCore.config.journal.offlineGraceMinutes) * 60000
            : std::numeric_limits<std::int64_t>::max();
        std::int64_t timeCutoffMs = wallNow
            - static_cast<std::int64_t>(this->mCore.config.journal.retentionHours) * 3600000;

        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;

            auto src = this->mCore.sourceFor(*dataset);
            if (!src)
                continue;
            auto extents = src->journalExtents(*dataset);
            if (!extents.has_value() || extents->empty())
                continue;

            auto appliedList = src->listApplied(*dataset);
            if (!appliedList.has_value())
                continue;
            std::unordered_map<OriginId, Seq> selfApplied;
            for (auto const& [origin, seq] : appliedList.value())
                selfApplied[origin] = seq;

            for (auto const& extent : extents.value()) {
                if (extent.maxSeq == 0)
                    continue;
                Seq safe = selfApplied.contains(extent.origin) ? selfApplied[extent.origin] : 0;
                for (auto const& node : this->mCore.config.nodes) {
                    if (node.id == this->mCore.config.nodeId)
                        continue;
                    Seq peerSeq = 0;
                    bool connected = false;
                    if (auto it = byNode.find(node.id); it != byNode.end()) {
                        auto const& conn = it->second;
                        connected = conn && conn->alive && conn->ready;
                        if (connected) {
                            std::lock_guard lock(conn->dataMutex);
                            auto datasetIt = conn->peerApplied.find(dataset->name);
                            if (datasetIt != conn->peerApplied.end()) {
                                auto originIt = datasetIt->second.find(extent.origin);
                                if (originIt != datasetIt->second.end())
                                    peerSeq = originIt->second;
                            }
                        }
                    }
                    if (!connected) {
                        auto seen = lastOnline.find(node.id);
                        std::int64_t last = seen == lastOnline.end() ? startedAt : seen->second;
                        if (now - last > graceMs) {
                            this->mCore.warnThrottled(
                                "trim-lag:" + std::to_string(node.id),
                                "DatabaseSync trimming past offline node "
                                + std::to_string(node.id) + " for dataset '" + dataset->name + "'"
                            );
                            continue;
                        }
                        peerSeq = 0;
                    }
                    safe = std::min(safe, peerSeq);
                }

                Seq target = 0;
                if (safe > 0) {
                    auto wallCut = src->journalWallCutoff(*dataset, extent.origin, timeCutoffMs);
                    if (wallCut.has_value() && wallCut.value() > 0)
                        target = std::max(target, std::min(safe, wallCut.value()));
                }
                auto countCut = src->journalCountCutoff(
                    *dataset, extent.origin,
                    static_cast<std::size_t>(this->mCore.config.journal.maxEntries)
                );
                if (countCut.has_value() && countCut.value() > 0)
                    target = std::max(target, countCut.value());
                if (target <= extent.floorSeq || target == 0)
                    continue;

                auto trimmed = src->trimJournal(*dataset, extent.origin, target);
                if (!trimmed.has_value())
                    this->mCore.warnThrottled(
                        "trim:" + dataset->name + ":" + std::to_string(extent.origin),
                        "DatabaseSync trim journal failed for " + dataset->name + ": "
                        + trimmed.error().message()
                    );
            }
        }
    }
}
