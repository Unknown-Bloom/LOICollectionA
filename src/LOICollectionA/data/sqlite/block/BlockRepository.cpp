#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/data/sync/SyncRuntime.h"

BlockRepository::BlockRepository(std::shared_ptr<BlockStore> store) : mStore(std::move(store)) {}

BlockRepository::~BlockRepository() = default;

ll::Expected<std::shared_ptr<BlockRepository>> BlockRepository::open(
    std::string dbPath, std::size_t connections) {
    auto pool = ConnectionPool::create(dbPath, connections);
    if (!pool)
        return ll::makeStringError(pool.error().message());

    auto store = BlockStore::create(*pool);
    if (!store)
        return ll::makeStringError(store.error().message());

    auto& runtime = LOICollection::data::sync::SyncRuntime::getInstance();
    if (runtime.enabled()) {
        auto stem = std::filesystem::path(dbPath).stem().string();
        auto dataset = "data:" + stem;
        if (runtime.config().hasDataset(dataset))
            runtime.mountDataset(dataset, **store);
        else if (runtime.config().hasDataset(stem))
            runtime.mountDataset(stem, **store);
    }

    return std::shared_ptr<BlockRepository>(new BlockRepository(std::move(*store)));
}

ll::Expected<std::shared_ptr<BlockRepository>> BlockRepository::fromStore(
    std::shared_ptr<BlockStore> store) {
    if (!store)
        return ll::makeStringError("null block store");
    
    return std::shared_ptr<BlockRepository>(new BlockRepository(std::move(store)));
}

ll::Expected<std::optional<std::string>> BlockRepository::metaGet(std::string_view key) {
    return mStore->metaGet(key);
}

ll::Expected<void> BlockRepository::metaSet(std::string_view key, std::string_view value) {
    return mStore->metaSet(key, value);
}

ll::Expected<void> BlockRepository::metaDel(std::string_view key) {
    return mStore->metaDel(key);
}

ll::Expected<void> BlockRepository::exec(std::string_view sql) {
    return mStore->exec(sql);
}
