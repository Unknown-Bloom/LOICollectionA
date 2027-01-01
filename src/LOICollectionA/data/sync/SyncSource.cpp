#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <utility>

#include "LOICollectionA/data/sync/SyncSource.h"

namespace LOICollection::data::sync {
    namespace source_detail_ns {
        ll::Unexpected unsupported() {
            return ll::makeStringError("sync source does not support this operation");
        }
    }

    ll::Expected<void> ISyncSource::initialize(DatasetState&) {
        return {};
    }

    ll::Expected<void> ISyncSource::claim(
        DatasetState&, std::string const&, std::string const&
    ) {
        return {};
    }

    void ISyncSource::shutdown() {}

    ll::Expected<Seq> ISyncSource::readApplied(DatasetState&, OriginId) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<std::vector<std::pair<OriginId, Seq>>> ISyncSource::listApplied(DatasetState&) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<void> ISyncSource::writeAppliedBatch(
        DatasetState&, std::vector<std::pair<OriginId, Seq>> const&
    ) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<std::vector<ChangeSet>> ISyncSource::readJournal(
        DatasetState&, OriginId, Seq, Seq, std::size_t
    ) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<std::vector<JournalExtent>> ISyncSource::journalExtents(DatasetState&) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<std::optional<JournalExtent>> ISyncSource::journalExtentFor(
        DatasetState& dataset, OriginId origin
    ) {
        auto extents = this->journalExtents(dataset);
        if (!extents.has_value())
            return ll::forwardError(extents.error());
        for (auto const& extent : *extents)
            if (extent.origin == origin)
                return std::optional<JournalExtent>{ extent };
        return std::optional<JournalExtent>{};
    }

    ll::Expected<Seq> ISyncSource::journalCountCutoff(DatasetState&, OriginId, std::size_t) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<Seq> ISyncSource::journalWallCutoff(DatasetState&, OriginId, std::int64_t) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<std::optional<CompactionFloor>> ISyncSource::trimJournal(
        DatasetState&, OriginId, Seq
    ) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<void> ISyncSource::applyBatch(
        DatasetState&, ChangeSet const&, bool, bool
    ) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<void> ISyncSource::applyBatchMany(
        DatasetState& dataset, std::vector<ChangeSet> const& changeSets, bool writeJournal, bool updateApplied
    ) {
        for (auto const& changeSet : changeSets) {
            auto applied = this->applyBatch(dataset, changeSet, writeJournal, updateApplied);
            if (!applied.has_value())
                return ll::forwardError(applied.error());
        }
        return {};
    }

    ll::Expected<void> ISyncSource::installSnapshot(
        DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows, Seq watermarkSeq
    ) {
        ChangeSet changeSet;
        changeSet.origin = origin;
        changeSet.seq = watermarkSeq;
        changeSet.rows = rows;
        return this->applyBatch(dataset, changeSet, false, true);
    }

    ll::Expected<SnapshotPage> ISyncSource::snapshotPage(
        DatasetState&, OriginId, std::string const&, std::size_t
    ) {
        return source_detail_ns::unsupported();
    }

    ll::Expected<OriginDigest> ISyncSource::originDigest(DatasetState& dataset, OriginId origin) {
        auto applied = this->readApplied(dataset, origin);
        if (!applied.has_value())
            return ll::forwardError(applied.error());
        OriginDigest digest;
        digest.origin = origin;
        digest.seq = applied.value();
        return digest;
    }

    ll::Expected<std::uint64_t> ISyncSource::cellCount(DatasetState&) {
        return std::uint64_t{ 0 };
    }

    ll::Expected<RowExplanation> ISyncSource::explainRow(
        DatasetState&, std::string_view, std::string_view
    ) {
        return source_detail_ns::unsupported();
    }

    SyncSourceRegistry& SyncSourceRegistry::getInstance() {
        static SyncSourceRegistry instance;
        return instance;
    }

    void SyncSourceRegistry::registerSource(std::string const& kind, std::shared_ptr<ISyncSource> source) {
        if (!source)
            return;

        std::lock_guard lock(this->mMutex);
        this->mSources[kind] = std::move(source);
    }

    std::shared_ptr<ISyncSource> SyncSourceRegistry::source(std::string_view kind) const {
        std::lock_guard lock(this->mMutex);
        auto it = this->mSources.find(std::string(kind));
        if (it == this->mSources.end())
            return {};
        return it->second;
    }
}
