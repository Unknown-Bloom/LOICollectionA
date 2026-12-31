#pragma once

#include <memory>
#include <span>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;
class SQLiteConnection;

namespace LOICollection::data::sync {
    class CaptureScope {
    public:
        virtual ~CaptureScope() = default;

        virtual ll::Expected<void> prepare(SQLiteConnection& conn) = 0;
        virtual void commit() = 0;
        virtual void abort() noexcept = 0;
    };

    LOICOLLECTION_A_NDAPI std::unique_ptr<CaptureScope> beginWriteScope(BlockStore& store, bool nested);

    LOICOLLECTION_A_API void recordRow(
        BlockStore& store, std::string_view table, std::string_view rowKey,
        ChangeKind kind, std::span<const BlockProp> cells
    );

    class ApplyGuard {
    public:
        LOICOLLECTION_A_API ApplyGuard() noexcept;
        LOICOLLECTION_A_API ~ApplyGuard();

        ApplyGuard(ApplyGuard const&) = delete;
        ApplyGuard& operator=(ApplyGuard const&) = delete;
    };

    LOICOLLECTION_A_NDAPI bool applying() noexcept;
}
