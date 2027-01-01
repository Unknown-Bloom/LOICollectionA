#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <tuple>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"

#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace sync_loopback_model {
    enum class Col { value };
}

namespace LOICollection::data {
    template <>
    struct TypedColumn<sync_loopback_model::Col> {
        using Types = std::tuple<std::string>;
    };
}

namespace sync_loopback_support {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using Table = TypedTable<sync_loopback_model::Col, 1>;
    using Col = sync_loopback_model::Col;

    inline SyncConfig makeConfig(NodeId id) {
        SyncConfig config;
        config.enabled = true;
        config.nodeId = id;
        config.bindAddress = "127.0.0.1";
        config.port = static_cast<std::uint16_t>(24800 + id);
        config.secret = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        config.nodes = {
            SyncNodeConfig{ 1, "127.0.0.1", 24801 },
            SyncNodeConfig{ 2, "127.0.0.1", 24802 }
        };
        config.datasets = { "data:test" };
        return config;
    }

    struct NodeEnv {
        std::filesystem::path dir;
        std::shared_ptr<ConnectionPool> pool;
        std::unique_ptr<BlockStore> store;
        std::unique_ptr<SyncRuntime> runtime;

        NodeEnv(std::filesystem::path root, NodeId id) {
            this->dir = root / ("node" + std::to_string(id));
            std::error_code ec;
            std::filesystem::create_directories(this->dir, ec);
            this->runtime = std::make_unique<SyncRuntime>(defaultSyncNodeDeps());
            auto configured = this->runtime->configure(makeConfig(id), this->dir);
            if (!configured.has_value())
                throw std::runtime_error(configured.error().message());
            auto createdPool = ConnectionPool::create((this->dir / "test.db").string(), 2);
            if (!createdPool.has_value())
                throw std::runtime_error(createdPool.error().message());
            this->pool = *createdPool;
            auto createdStore = BlockStore::create(this->pool);
            if (!createdStore.has_value())
                throw std::runtime_error(createdStore.error().message());
            this->store = std::move(*createdStore);
            this->runtime->mountDataset("data:test", *this->store);
        }
    };
}

TEST(SyncLoopbackTest, RealAsioTransportConvergesBetweenIndependentRuntimes) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_loopback_support;
    namespace fs = std::filesystem;

    auto root = fs::temp_directory_path() / "loicollectiona-sync-loopback";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    NodeEnv node1(root, 1);
    NodeEnv node2(root, 2);

    auto table1 = Table::open(*node1.store, "Players");
    ASSERT_TRUE(table1.has_value()) << table1.error().message();
    auto table2 = Table::open(*node2.store, "Players");
    ASSERT_TRUE(table2.has_value()) << table2.error().message();

    auto started1 = node1.runtime->start();
    ASSERT_TRUE(started1.has_value()) << started1.error().message();
    auto started2 = node2.runtime->start();
    ASSERT_TRUE(started2.has_value()) << started2.error().message();

    ASSERT_TRUE(table1->set("row-1", Col::value, std::string("hello")).has_value());

    bool converged = false;
    std::mutex waitMutex;
    std::condition_variable waitCv;
    std::unique_lock waitLock(waitMutex);
    for (int attempt = 0; attempt < 500; ++attempt) {
        auto row = table2->getRow("row-1");
        if (row.has_value()) {
            auto it = row->find("value");
            if (it != row->end() && it->second == "hello") {
                converged = true;
                break;
            }
        }
        waitCv.wait_for(waitLock, std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(converged);

    node1.runtime->stop();
    node2.runtime->stop();
    fs::remove_all(root, ec);
}
