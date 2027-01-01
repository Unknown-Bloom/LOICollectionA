#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/TimeFold.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

#include "LOICollectionA/utils/core/ChaCha20.h"
#include "LOICollectionA/utils/core/Hmac.h"
#include "LOICollectionA/utils/core/Sha256.h"

namespace sync_test_model {
    enum class Col { name, count, xuid };
}

namespace LOICollection::data {
    template <>
    struct TypedColumn<sync_test_model::Col> {
        using Types = std::tuple<std::string, long long, std::string>;
    };
}

namespace sync_test_support {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using Table = TypedTable<sync_test_model::Col, 1>;
    using Col = sync_test_model::Col;
    using LOICollection::utils::ChaCha20;
    using LOICollection::utils::Hmac;
    using LOICollection::utils::Sha256;

    inline std::string hex(std::string_view bytes) {
        static char const* digits = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2);
        for (unsigned char c : bytes) {
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0x0f]);
        }
        return out;
    }

    inline BlockProp textCell(std::int32_t key, std::string value) {
        return BlockProp{ key, PayloadType::Text, 0, 0.0, std::move(value) };
    }

    inline RowChange upsertRow(
        std::string table, std::string key, std::vector<BlockProp> cells
    ) {
        RowChange row;
        row.table = std::move(table);
        row.key = std::move(key);
        row.kind = ChangeKind::Upsert;
        row.cells = std::move(cells);
        return row;
    }

    inline RowChange deleteRow(std::string table, std::string key) {
        RowChange row;
        row.table = std::move(table);
        row.key = std::move(key);
        row.kind = ChangeKind::Delete;
        return row;
    }

    inline ChangeSet makeChange(
        OriginId origin, Seq seq, std::int64_t wall, std::vector<RowChange> rows
    ) {
        ChangeSet changeSet;
        changeSet.origin = origin;
        changeSet.seq = seq;
        changeSet.hlc = Hlc{ wall, 0 };
        changeSet.rows = std::move(rows);
        return changeSet;
    }

    inline ll::Expected<std::vector<RowChange>> sqliteSnapshotAll(
        ISyncSource& source, DatasetState& dataset, OriginId origin, std::size_t pageSize
    ) {
        std::vector<RowChange> out;
        std::string afterKey;
        for (;;) {
            auto page = source.snapshotPage(dataset, origin, afterKey, pageSize);
            if (!page.has_value())
                return ll::forwardError(page.error());
            std::size_t count = page.value().rows.size();
            if (count == 0)
                break;
            for (auto& row : page.value().rows)
                out.push_back(std::move(row));
            if (count < pageSize || page.value().nextKey.empty())
                break;
            afterKey = page.value().nextKey;
        }
        return out;
    }

    inline std::optional<JournalExtent> findExtent(
        std::vector<JournalExtent> const& extents, OriginId origin
    ) {
        for (auto const& extent : extents)
            if (extent.origin == origin)
                return extent;
        return std::nullopt;
    }

    struct Env {
        std::filesystem::path dir;
        std::shared_ptr<BlockRepository> repo;
        std::string error;

        Env(std::string const& tag, NodeId id, int nodes = 1) {
            auto& runtime = SyncRuntime::getInstance();
            runtime.shutdown();

            dir = std::filesystem::temp_directory_path() / ("loicollectiona-sync-" + tag);
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            std::filesystem::create_directories(dir, ec);

            SyncConfig config;
            config.enabled = true;
            config.nodeId = id;
            config.bindAddress = "127.0.0.1";
            config.port = static_cast<std::uint16_t>(24500 + id);
            config.secret = "0123456789abcdef0123456789abcdef";
            config.nodes.clear();
            for (int i = 1; i <= nodes; ++i)
                config.nodes.push_back(SyncNodeConfig{
                    static_cast<NodeId>(i), "127.0.0.1", static_cast<std::uint16_t>(24500 + i)
                });
            if (config.findNode(id) == nullptr)
                config.nodes.push_back(SyncNodeConfig{
                    id, "127.0.0.1", static_cast<std::uint16_t>(24500 + id)
                });
            config.datasets = { "testds" };

            auto configured = runtime.configure(config, dir);
            if (!configured.has_value()) {
                error = configured.error().message();
                return;
            }

            auto opened = BlockRepository::open((dir / "testds.db").string(), 2);
            if (!opened.has_value()) {
                error = opened.error().message();
                return;
            }
            repo = std::move(*opened);
        }

        ~Env() {
            SyncRuntime::getInstance().shutdown();
            repo.reset();
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    };
}

TEST(SyncCryptoTest, HashHmacAndChaChaVectors) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    auto digest = Sha256::compute("abc");
    EXPECT_EQ(Sha256::toHex(digest), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    std::string key(20, static_cast<char>(0x0b));
    auto mac = Hmac::sha256(key, "Hi There");
    EXPECT_EQ(
        hex(mac),
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"
    );
    EXPECT_TRUE(Hmac::constantTimeEquals(mac, mac));
    EXPECT_FALSE(Hmac::constantTimeEquals(mac, std::string("short")));

    std::string chachaKey;
    for (int i = 0; i < 32; ++i)
        chachaKey.push_back(static_cast<char>(i));
    std::string nonce = std::string("\x00\x00\x00\x09\x00\x00\x00\x4a\x00\x00\x00\x00", 12);
    auto stream = ChaCha20::keystream(chachaKey, nonce, 1, 64);
    ASSERT_EQ(stream.size(), 64u);
    EXPECT_EQ(
        hex(stream),
        "10f1e7e4d13b5915500fdd1fa32071c4"
        "c7d1f4c733c068030422aa9ac3d46c4e"
        "d2826446079faa0914c2d705d98b02a2"
        "b5129cd1de164eb9cbd083e8a2503c4e"
    );

    auto encrypted = ChaCha20::crypt(chachaKey, nonce, 7, "hello world");
    EXPECT_EQ(ChaCha20::crypt(chachaKey, nonce, 7, encrypted), "hello world");
}

TEST(SyncProtocolTest, ChangeSetAndMessageRoundTrip) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    ChangeSet changeSet;
    changeSet.origin = 7;
    changeSet.seq = 42;
    changeSet.hlc = Hlc{ 1234, 5 };

    RowChange row;
    row.table = "Players";
    row.key = "x:1001";
    row.kind = ChangeKind::Upsert;
    row.cells.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, std::string("Alice") });
    row.cells.push_back(BlockProp{ 1, PayloadType::Int, 9, 0.0, {} });
    changeSet.rows.push_back(row);

    auto encoded = encodeChangeSet(changeSet);
    ASSERT_TRUE(encoded.has_value());
    auto decoded = decodeChangeSet(*encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->origin, 7u);
    EXPECT_EQ(decoded->seq, 42u);
    EXPECT_EQ(decoded->hlc.wall, 1234);
    EXPECT_EQ(decoded->hlc.logic, 5u);
    ASSERT_EQ(decoded->rows.size(), 1u);
    EXPECT_EQ(decoded->rows[0].key, "x:1001");
    ASSERT_EQ(decoded->rows[0].cells.size(), 2u);
    EXPECT_EQ(decoded->rows[0].cells[0].textValue, "Alice");
    EXPECT_EQ(decoded->rows[0].cells[1].intValue, 9);

    SyncMessage message;
    message.term = 3;
    message.dataset = "testds";
    message.changeSets.push_back(changeSet);
    message.tree.emplace_back(2, 1);
    auto encodedMessage = encodeMessage(message);
    ASSERT_TRUE(encodedMessage.has_value());
    auto decodedMessage = decodeMessage(MessageType::ChangeBatch, *encodedMessage);
    ASSERT_TRUE(decodedMessage.has_value());
    EXPECT_EQ(decodedMessage->term, 3u);
    EXPECT_EQ(decodedMessage->dataset, "testds");
    ASSERT_EQ(decodedMessage->changeSets.size(), 1u);
    ASSERT_EQ(decodedMessage->tree.size(), 1u);
    EXPECT_EQ(decodedMessage->tree[0].first, 2u);
    EXPECT_EQ(decodedMessage->tree[0].second, 1u);

    TableSchema schema;
    schema.dataset = "testds";
    schema.name = "Players";
    schema.columns = {
        { "name", ColumnAffinity::Text, false },
        { "count", ColumnAffinity::Integer, false },
        { "xuid", ColumnAffinity::Text, false }
    };
    ASSERT_TRUE(schema.rowXuidSlot().has_value());
    EXPECT_EQ(*schema.rowXuidSlot(), 2u);
    EXPECT_FALSE(schema.fingerprint().empty());
}

TEST(SyncProtocolTest, SecureSessionRejectsTamperAndReplay) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    std::string sessionKey = "session-key-0123456789abcdef012345";
    SecureSession initiator(sessionKey, true);
    SecureSession responder(sessionKey, false);

    auto sealed = initiator.seal(MessageType::Ping, "payload");
    ASSERT_TRUE(sealed.has_value());
    auto opened = responder.open(*sealed);
    ASSERT_TRUE(opened.has_value());
    EXPECT_EQ(opened->type, MessageType::Ping);
    EXPECT_EQ(opened->payload, "payload");

    auto tampered = *sealed;
    tampered[15] ^= 1;
    EXPECT_FALSE(responder.open(tampered).has_value());

    auto replay = responder.open(*sealed);
    EXPECT_FALSE(replay.has_value());

    auto second = initiator.seal(MessageType::Pong, "next");
    ASSERT_TRUE(second.has_value());
    auto secondOpened = responder.open(*second);
    ASSERT_TRUE(secondOpened.has_value());
    EXPECT_EQ(secondOpened->payload, "next");
}

TEST(SyncStorageTest, CaptureMergesNestedTransactionsAndRollsBack) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("capture", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();

    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();

    SyncRuntime::getInstance().identities().record("uuid-1", "1001", "Alice", true);

    auto outer = table->tx();
    ASSERT_TRUE(outer.has_value());
    ASSERT_TRUE(outer->set("uuid-1", Col::name, std::string("Alice")).has_value());

    auto inner = table->tx();
    ASSERT_TRUE(inner.has_value());
    ASSERT_TRUE(inner->set("uuid-1", Col::count, 5LL).has_value());
    ASSERT_TRUE(inner->rollback().has_value());

    ASSERT_TRUE(outer->set("uuid-1", Col::count, 7LL).has_value());
    ASSERT_TRUE(outer->commit().has_value());

    auto extents = journal::journalExtents(store);
    ASSERT_TRUE(extents.has_value());
    ASSERT_EQ(extents->size(), 1u);
    EXPECT_EQ((*extents)[0].origin, 1u);
    EXPECT_EQ((*extents)[0].minSeq, 1u);
    EXPECT_EQ((*extents)[0].maxSeq, 1u);

    auto log = journal::readJournal(store, 1, 1, 1, 16);
    ASSERT_TRUE(log.has_value());
    ASSERT_EQ(log->size(), 1u);
    auto const& changeSet = log->front();
    ASSERT_EQ(changeSet.rows.size(), 1u);
    EXPECT_EQ(changeSet.rows[0].key, "x:1001");
    EXPECT_EQ(changeSet.rows[0].kind, ChangeKind::Upsert);

    bool hasName = false;
    bool hasCount = false;
    bool hasXuid = false;
    for (auto const& cell : changeSet.rows[0].cells) {
        if (cell.key == 0 && cell.textValue == "Alice")
            hasName = true;
        if (cell.key == 1 && cell.intValue == 7)
            hasCount = true;
        if (cell.key == 2 && cell.textValue == "1001")
            hasXuid = true;
    }
    EXPECT_TRUE(hasName);
    EXPECT_TRUE(hasCount);
    EXPECT_TRUE(hasXuid);

    auto rolled = table->tx();
    ASSERT_TRUE(rolled.has_value());
    ASSERT_TRUE(rolled->set("uuid-1", Col::count, 123LL).has_value());
    ASSERT_TRUE(rolled->rollback().has_value());

    auto afterRollback = journal::journalExtents(store);
    ASSERT_TRUE(afterRollback.has_value());
    EXPECT_EQ((*afterRollback)[0].maxSeq, 1u);

    auto row = table->getRow("uuid-1");
    ASSERT_TRUE(row.has_value());
    auto countIt = row->find("count");
    ASSERT_NE(countIt, row->end());
    EXPECT_EQ(countIt->second, "7");

    ASSERT_TRUE(table->del("uuid-1").has_value());
    auto deleted = journal::readJournal(store, 1, 2, 2, 16);
    ASSERT_TRUE(deleted.has_value());
    ASSERT_EQ(deleted->size(), 1u);
    ASSERT_EQ(deleted->front().rows.size(), 1u);
    EXPECT_EQ(deleted->front().rows[0].key, "x:1001");
    EXPECT_EQ(deleted->front().rows[0].kind, ChangeKind::Delete);

    auto snapshot = source::snapshotTable(*SyncRuntime::getInstance().dataset("testds"), "Players");
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_TRUE(snapshot->empty());

    auto owned = source::snapshotTable(*SyncRuntime::getInstance().dataset("testds"), "Players", 1);
    ASSERT_TRUE(owned.has_value());
    ASSERT_EQ(owned->size(), 1u);
    EXPECT_EQ((*owned)[0].key, "x:1001");
    EXPECT_EQ((*owned)[0].kind, ChangeKind::Delete);
    EXPECT_EQ((*owned)[0].origin, 1u);
    EXPECT_GT((*owned)[0].hlc.wall, 0);
    EXPECT_TRUE((*owned)[0].cells.empty());
    EXPECT_TRUE((*owned)[0].versions.empty());

    auto foreign = source::snapshotTable(*SyncRuntime::getInstance().dataset("testds"), "Players", 2);
    ASSERT_TRUE(foreign.has_value());
    EXPECT_TRUE(foreign->empty());
}

TEST(SyncStorageTest, ConvergesRemoteWritesThenClaimsPlayer) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    std::vector<ChangeSet> changes;
    {
        sync_test_support::Env env("converge", 1, 2);
        ASSERT_TRUE(env.repo != nullptr) << env.error;
        auto& store = env.repo->store();

        auto table = Table::open(store, "Players");
        ASSERT_TRUE(table.has_value()) << table.error().message();
        SyncRuntime::getInstance().identities().record("uuid-1", "1001", "Alice", true);
        ASSERT_TRUE(table->set("uuid-1", Col::name, std::string("Alice")).has_value());
        ASSERT_TRUE(table->set("uuid-1", Col::count, 5LL).has_value());

        auto log = journal::readJournal(store, 1, 1, 2, 16);
        ASSERT_TRUE(log.has_value());
        ASSERT_EQ(log->size(), 2u);
        changes = std::move(*log);
    }

    {
        sync_test_support::Env env("converge", 2, 2);
        ASSERT_TRUE(env.repo != nullptr) << env.error;
        auto& store = env.repo->store();
        auto* dataset = SyncRuntime::getInstance().dataset("testds");
        ASSERT_NE(dataset, nullptr);

        auto table = Table::open(store, "Players");
        ASSERT_TRUE(table.has_value()) << table.error().message();

        for (auto const& changeSet : changes) {
            auto applied = source::applyChangeSet(*dataset, changeSet, true, true);
            ASSERT_TRUE(applied.has_value()) << applied.error().message();
        }

        auto row = table->getRow("x:1001");
        ASSERT_TRUE(row.has_value());
        ASSERT_NE(row->find("name"), row->end());
        EXPECT_EQ(row->at("name"), "Alice");
        EXPECT_EQ(row->at("count"), "5");
        EXPECT_EQ(row->at("xuid"), "1001");

        auto schema = SyncRuntime::getInstance().findTableSchema("testds", "Players");
        ASSERT_TRUE(schema.has_value());
        auto xuidSlot = schema->rowXuidSlot();
        ASSERT_TRUE(xuidSlot.has_value());
        ASSERT_LT(*xuidSlot, schema->columns.size());
        EXPECT_EQ(schema->columns[*xuidSlot].name, "xuid");

        auto snapshot = source::snapshotTable(*dataset, "Players");
        ASSERT_TRUE(snapshot.has_value());
        ASSERT_EQ(snapshot->size(), 1u);
        EXPECT_EQ((*snapshot)[0].key, "x:1001");

        SyncRuntime::getInstance().identities().record("uuid-2", "1001", "Alice", true);
        SyncRuntime::getInstance().claimPlayer("1001", "uuid-2");

        auto local = table->getRow("uuid-2");
        ASSERT_TRUE(local.has_value());
        ASSERT_NE(local->find("name"), local->end());
        EXPECT_EQ(local->at("name"), "Alice");

        auto canonical = table->has("x:1001");
        ASSERT_TRUE(canonical.has_value());
        EXPECT_FALSE(canonical.value());

        ChangeSet stale;
        stale.origin = 3;
        stale.seq = 1;
        stale.hlc = Hlc{ 1, 0 };
        RowChange staleRow;
        staleRow.table = "Players";
        staleRow.key = "x:1001";
        staleRow.kind = ChangeKind::Upsert;
        staleRow.cells.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, std::string("Stale") });
        stale.rows.push_back(staleRow);
        ASSERT_TRUE(source::applyChangeSet(*dataset, stale, true, true).has_value());

        auto afterStale = table->getRow("uuid-2");
        ASSERT_TRUE(afterStale.has_value());
        EXPECT_EQ(afterStale->at("name"), "Alice");

        ChangeSet fresh;
        fresh.origin = 3;
        fresh.seq = 2;
        fresh.hlc = Hlc{ HlcClock::nowMilliseconds() + 100'000, 0 };
        RowChange freshRow;
        freshRow.table = "Players";
        freshRow.key = "x:1001";
        freshRow.kind = ChangeKind::Upsert;
        freshRow.cells.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, std::string("Fresh") });
        fresh.rows.push_back(freshRow);
        ASSERT_TRUE(source::applyChangeSet(*dataset, fresh, true, true).has_value());

        auto afterFresh = table->getRow("uuid-2");
        ASSERT_TRUE(afterFresh.has_value());
        EXPECT_EQ(afterFresh->at("name"), "Fresh");

        ASSERT_TRUE(table->set("uuid-2", Col::count, 11LL).has_value());
        auto localLog = journal::readJournal(store, 2, 1, 1, 16);
        ASSERT_TRUE(localLog.has_value());
        ASSERT_GE(localLog->size(), 1u);
        EXPECT_EQ(localLog->back().rows[0].key, "x:1001");
    }
}

TEST(SyncStorageTest, TimeFoldCapturesAndAppliesAbsoluteValues) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("timefold", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);

    auto fold = TimeFold::open(*env.repo, "WalletOutDaily", TimeBucket::Day);
    ASSERT_TRUE(fold.has_value()) << fold.error().message();

    auto batch = WriteBatch::begin(store);
    ASSERT_TRUE(batch.has_value());
    ASSERT_TRUE(fold->add(**batch, "g", 10, 5).has_value());
    ASSERT_TRUE((*batch)->commit().has_value());

    auto localExtents = journal::journalExtents(store);
    ASSERT_TRUE(localExtents.has_value());
    ASSERT_EQ(localExtents->size(), 1u);
    ASSERT_GE((*localExtents)[0].maxSeq, 1u);

    auto localLog = journal::readJournal(store, 1, 1, (*localExtents)[0].maxSeq, 16);
    ASSERT_TRUE(localLog.has_value());
    ASSERT_FALSE(localLog->empty());
    bool foundTable = false;
    for (auto const& changeSet : *localLog) {
        for (auto const& row : changeSet.rows) {
            if (row.table != timeFoldTable("WalletOutDaily"))
                continue;
            foundTable = true;
            EXPECT_EQ(row.kind, ChangeKind::Upsert);
            EXPECT_EQ(row.cells.size(), 5u);
            for (auto const& cell : row.cells)
                EXPECT_EQ(cell.type, PayloadType::Int);
        }
    }
    EXPECT_TRUE(foundTable);

    std::int64_t bucket = fold->bucketStart(0);
    ChangeSet remote;
    remote.origin = 2;
    remote.seq = 1;
    remote.hlc = Hlc{ HlcClock::nowMilliseconds() + 100'000, 0 };
    RowChange remoteRow;
    remoteRow.table = timeFoldTable("WalletOutDaily");
    remoteRow.key = "1:g:" + std::to_string(bucket);
    remoteRow.kind = ChangeKind::Upsert;
    remoteRow.cells.push_back(BlockProp{ 0, PayloadType::Int, bucket, 0.0, {} });
    remoteRow.cells.push_back(BlockProp{ 1, PayloadType::Int, 2, 0.0, {} });
    remoteRow.cells.push_back(BlockProp{ 2, PayloadType::Int, 30, 0.0, {} });
    remoteRow.cells.push_back(BlockProp{ 3, PayloadType::Int, 10, 0.0, {} });
    remoteRow.cells.push_back(BlockProp{ 4, PayloadType::Int, 20, 0.0, {} });
    remote.rows.push_back(remoteRow);
    ASSERT_TRUE(source::applyChangeSet(*dataset, remote, true, true).has_value());

    auto value = fold->get("g", 0);
    ASSERT_TRUE(value.has_value()) << value.error().message();
    EXPECT_EQ(value->count, 2);
    EXPECT_EQ(value->sum, 30);
    EXPECT_EQ(value->min, 10);
    EXPECT_EQ(value->max, 20);
}

TEST(SyncStorageTest, TrimWritesFloorAndAdvancesExtent) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("trim-floor", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto source = SyncRuntime::getInstance().sources().source("sqlite");
    ASSERT_TRUE(source != nullptr);

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 1, 1000, { upsertRow("Players", "x:1", { textCell(0, "A") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 2, 2000, { upsertRow("Players", "x:2", { textCell(0, "B") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 3, 3000, { deleteRow("Players", "x:2") }),
        true, true
    ).has_value());

    auto before = journal::journalExtents(store);
    ASSERT_TRUE(before.has_value());
    auto beforeExtent = findExtent(*before, 1);
    ASSERT_TRUE(beforeExtent.has_value());
    EXPECT_EQ(beforeExtent->minSeq, 1u);
    EXPECT_EQ(beforeExtent->maxSeq, 3u);
    EXPECT_EQ(beforeExtent->floorSeq, 0u);

    auto trimmed = source->trimJournal(*dataset, 1, 1);
    ASSERT_TRUE(trimmed.has_value()) << trimmed.error().message();
    ASSERT_TRUE(trimmed.value().has_value());
    EXPECT_EQ(trimmed.value()->seq, 1u);
    EXPECT_EQ(trimmed.value()->hlc.wall, 1000);

    auto floor = journal::readCompactionFloor(store, 1);
    ASSERT_TRUE(floor.has_value());
    ASSERT_TRUE(floor.value().has_value());
    EXPECT_EQ(floor.value()->seq, 1u);

    auto after = journal::journalExtents(store);
    ASSERT_TRUE(after.has_value());
    auto afterExtent = findExtent(*after, 1);
    ASSERT_TRUE(afterExtent.has_value());
    EXPECT_EQ(afterExtent->floorSeq, 1u);
    EXPECT_EQ(afterExtent->floorHlc.wall, 1000);
    EXPECT_EQ(afterExtent->minSeq, 2u);
    EXPECT_EQ(afterExtent->maxSeq, 3u);

    auto trimmedRange = journal::readJournal(store, 1, 1, 1, 16);
    ASSERT_TRUE(trimmedRange.has_value());
    EXPECT_TRUE(trimmedRange->empty());
    auto remaining = journal::readJournal(store, 1, 2, 3, 16);
    ASSERT_TRUE(remaining.has_value());
    EXPECT_EQ(remaining->size(), 2u);

    auto snapshot = source::snapshotTable(*dataset, "Players", 1);
    ASSERT_TRUE(snapshot.has_value());
    bool foundLive = false;
    bool foundTombstone = false;
    for (auto const& row : *snapshot) {
        if (row.key == "x:1" && row.kind == ChangeKind::Upsert) {
            foundLive = true;
            EXPECT_FALSE(row.cells.empty());
            EXPECT_EQ(row.cells.size(), row.versions.size());
        }
        if (row.key == "x:2" && row.kind == ChangeKind::Delete) {
            foundTombstone = true;
            EXPECT_TRUE(row.cells.empty());
        }
    }
    EXPECT_TRUE(foundLive);
    EXPECT_TRUE(foundTombstone);
}

TEST(SyncStorageTest, JournalCutoffsDriveForcedTrim) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("trim-cutoff", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto source = SyncRuntime::getInstance().sources().source("sqlite");
    ASSERT_TRUE(source != nullptr);

    for (Seq seq = 1; seq <= 5; ++seq) {
        ASSERT_TRUE(source::applyChangeSet(
            *dataset,
            makeChange(1, seq, static_cast<std::int64_t>(seq) * 1000, {
                upsertRow("Players", "x:1", {
                    textCell(0, "v" + std::to_string(seq))
                })
            }),
            true, true
        ).has_value());
    }

    auto countCut = journal::journalCountCutoff(store, 1, 2);
    ASSERT_TRUE(countCut.has_value());
    EXPECT_EQ(countCut.value(), 3u);
    auto wallCut = journal::journalWallCutoff(store, 1, 3001);
    ASSERT_TRUE(wallCut.has_value());
    EXPECT_EQ(wallCut.value(), 3u);
    auto noWall = journal::journalWallCutoff(store, 1, 0);
    ASSERT_TRUE(noWall.has_value());
    EXPECT_EQ(noWall.value(), 0u);

    auto trimmed = source->trimJournal(*dataset, 1, countCut.value());
    ASSERT_TRUE(trimmed.has_value()) << trimmed.error().message();
    ASSERT_TRUE(trimmed.value().has_value());
    EXPECT_EQ(trimmed.value()->seq, 3u);

    auto extents = journal::journalExtents(store);
    ASSERT_TRUE(extents.has_value());
    auto extent = findExtent(*extents, 1);
    ASSERT_TRUE(extent.has_value());
    EXPECT_EQ(extent->floorSeq, 3u);
    EXPECT_EQ(extent->minSeq, 4u);
    EXPECT_EQ(extent->maxSeq, 5u);

    auto again = source->trimJournal(*dataset, 1, 2);
    ASSERT_TRUE(again.has_value());
    EXPECT_FALSE(again.value().has_value());

    auto forced = source->trimJournal(*dataset, 1, journal::journalCountCutoff(store, 1, 1).value());
    ASSERT_TRUE(forced.has_value()) << forced.error().message();
    ASSERT_TRUE(forced.value().has_value());
    EXPECT_EQ(forced.value()->seq, 4u);
    auto tailExtents = journal::journalExtents(store);
    ASSERT_TRUE(tailExtents.has_value());
    auto tailExtent = findExtent(*tailExtents, 1);
    ASSERT_TRUE(tailExtent.has_value());
    EXPECT_EQ(tailExtent->floorSeq, 4u);
    EXPECT_EQ(tailExtent->minSeq, 5u);
    EXPECT_EQ(tailExtent->maxSeq, 5u);
}

TEST(SyncStorageTest, CellGcDropsOldRowsAndKeepsLiveOrAboveRetention) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("cell-gc", 1, 3);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto source = SyncRuntime::getInstance().sources().source("sqlite");
    ASSERT_TRUE(source != nullptr);

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(3, 1, 2500, { upsertRow("Players", "x:anchor", { textCell(0, "Anchor") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 1000, { upsertRow("Players", "x:old", { textCell(0, "Old") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 2, 2000, { deleteRow("Players", "x:old") }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 3, 2800, { upsertRow("Players", "x:recent", { textCell(0, "Recent") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 4, 2800, { deleteRow("Players", "x:recent") }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 5, 3000, { upsertRow("Players", "x:live", { textCell(0, "Live") }) }),
        true, true
    ).has_value());

    auto firstTrim = source->trimJournal(*dataset, 3, 1);
    ASSERT_TRUE(firstTrim.has_value()) << firstTrim.error().message();
    ASSERT_TRUE(firstTrim.value().has_value());

    auto beforeGc = journal::listCellVersions(store, "Players");
    ASSERT_TRUE(beforeGc.has_value());
    EXPECT_TRUE(beforeGc->contains("x:old"));
    EXPECT_TRUE(beforeGc->contains("x:recent"));
    EXPECT_TRUE(beforeGc->contains("x:live"));

    auto secondTrim = source->trimJournal(*dataset, 2, 5);
    ASSERT_TRUE(secondTrim.has_value()) << secondTrim.error().message();
    ASSERT_TRUE(secondTrim.value().has_value());
    EXPECT_EQ(secondTrim.value()->seq, 5u);

    auto cells = journal::listCellVersions(store, "Players");
    ASSERT_TRUE(cells.has_value());
    EXPECT_FALSE(cells->contains("x:old"));
    EXPECT_TRUE(cells->contains("x:anchor"));
    EXPECT_TRUE(cells->contains("x:recent"));
    ASSERT_TRUE(cells->contains("x:live"));

    auto recent = cells->find("x:recent");
    ASSERT_NE(recent, cells->end());
    bool foundRecentTombstone = false;
    for (auto const& [slot, version] : recent->second) {
        if (slot == -1 && version.wall == 2800)
            foundRecentTombstone = true;
    }
    EXPECT_TRUE(foundRecentTombstone);
}

TEST(SyncStorageTest, StaleWriteBelowRetentionIsRejected) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("stale-guard", 1, 3);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto source = SyncRuntime::getInstance().sources().source("sqlite");
    ASSERT_TRUE(source != nullptr);

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(3, 1, 2500, { upsertRow("Players", "x:anchor", { textCell(0, "Anchor") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 1000, { upsertRow("Players", "x:old", { textCell(0, "Old") }) }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 2, 2000, { deleteRow("Players", "x:old") }),
        true, true
    ).has_value());
    auto anchorTrim = source->trimJournal(*dataset, 3, 1);
    ASSERT_TRUE(anchorTrim.has_value()) << anchorTrim.error().message();
    ASSERT_TRUE(anchorTrim.value().has_value());
    auto oldTrim = source->trimJournal(*dataset, 2, 2);
    ASSERT_TRUE(oldTrim.has_value()) << oldTrim.error().message();
    ASSERT_TRUE(oldTrim.value().has_value());

    auto cells = journal::listCellVersions(store, "Players");
    ASSERT_TRUE(cells.has_value());
    EXPECT_FALSE(cells->contains("x:old"));

    auto before = dataset->staleRejected.load();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(4, 1, 1500, { upsertRow("Players", "x:old", { textCell(0, "Ghost") }) }),
        false, false
    ).has_value());
    EXPECT_GT(dataset->staleRejected.load(), before);
    auto ghost = table->has("x:old");
    ASSERT_TRUE(ghost.has_value());
    EXPECT_FALSE(ghost.value());

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(4, 2, 2600, { upsertRow("Players", "x:old", { textCell(0, "Fresh") }) }),
        false, false
    ).has_value());
    auto fresh = table->has("x:old");
    ASSERT_TRUE(fresh.has_value());
    EXPECT_TRUE(fresh.value());
}

TEST(SyncStorageTest, SnapshotPaginationMatchesWhole) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("snapshot-pages", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto players = Table::open(store, "Players");
    ASSERT_TRUE(players.has_value()) << players.error().message();
    auto records = Table::open(store, "Records");
    ASSERT_TRUE(records.has_value()) << records.error().message();
    auto source = SyncRuntime::getInstance().sources().source("sqlite");
    ASSERT_TRUE(source != nullptr);

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 1, 5000, {
            upsertRow("Players", "x:1", { textCell(0, "a"), textCell(2, "1") }),
            upsertRow("Players", "x:2", { textCell(0, "b"), textCell(2, "2") }),
            upsertRow("Players", "x:3", { textCell(0, "c"), textCell(2, "3") }),
            upsertRow("Records", "x:r1", { textCell(0, "r1"), textCell(2, "r1") }),
            upsertRow("Records", "x:r2", { textCell(0, "r2"), textCell(2, "r2") })
        }),
        true, true
    ).has_value());
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 2, 6000, { deleteRow("Players", "x:2") }),
        true, true
    ).has_value());

    auto full = sqliteSnapshotAll(*source, *dataset, 1, 100);
    ASSERT_TRUE(full.has_value()) << full.error().message();
    ASSERT_EQ(full->size(), 5u);
    EXPECT_EQ((*full)[0].table, "Players");
    EXPECT_EQ((*full)[0].key, "x:1");
    EXPECT_EQ((*full)[0].kind, ChangeKind::Upsert);
    EXPECT_EQ((*full)[1].key, "x:2");
    EXPECT_EQ((*full)[1].kind, ChangeKind::Delete);
    EXPECT_EQ((*full)[2].key, "x:3");
    EXPECT_EQ((*full)[3].table, "Records");
    EXPECT_EQ((*full)[3].key, "x:r1");
    EXPECT_EQ((*full)[4].key, "x:r2");

    std::vector<std::size_t> sizes = { 1, 2, 3, 4, 8 };
    for (std::size_t pageSize : sizes) {
        auto paged = sqliteSnapshotAll(*source, *dataset, 1, pageSize);
        ASSERT_TRUE(paged.has_value()) << paged.error().message();
        ASSERT_EQ(paged->size(), full->size());
        for (std::size_t i = 0; i < paged->size(); ++i) {
            EXPECT_EQ((*paged)[i].table, (*full)[i].table);
            EXPECT_EQ((*paged)[i].key, (*full)[i].key);
            EXPECT_EQ((*paged)[i].kind, (*full)[i].kind);
            EXPECT_EQ((*paged)[i].origin, (*full)[i].origin);
            EXPECT_EQ((*paged)[i].hlc.wall, (*full)[i].hlc.wall);
            EXPECT_EQ((*paged)[i].cells.size(), (*full)[i].cells.size());
            EXPECT_EQ((*paged)[i].versions.size(), (*full)[i].versions.size());
        }
    }

    auto other = sqliteSnapshotAll(*source, *dataset, 9, 2);
    ASSERT_TRUE(other.has_value());
    EXPECT_TRUE(other->empty());
    auto emptyPage = source->snapshotPage(*dataset, 9, "", 2);
    ASSERT_TRUE(emptyPage.has_value());
    EXPECT_TRUE(emptyPage->rows.empty());
    EXPECT_TRUE(emptyPage->nextKey.empty());
}

TEST(SyncStorageTest, BatchVersionPreloadAppliesMultipleRowsPerTable) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("batch-preload", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();

    auto first = makeChange(2, 1, 5000, {
        upsertRow("Players", "x:10", {
            textCell(0, "A"), BlockProp{ 1, PayloadType::Int, 10, 0.0, {} }, textCell(2, "10")
        }),
        upsertRow("Players", "x:11", {
            textCell(0, "B"), BlockProp{ 1, PayloadType::Int, 11, 0.0, {} }, textCell(2, "11")
        })
    });
    ASSERT_TRUE(source::applyChangeSet(*dataset, first, true, true).has_value());

    auto second = makeChange(2, 2, 6000, {
        upsertRow("Players", "x:10", { textCell(0, "A2"), textCell(2, "10") })
    });
    ASSERT_TRUE(source::applyChangeSet(*dataset, second, true, true).has_value());

    auto stale = makeChange(2, 3, 4000, {
        upsertRow("Players", "x:10", { textCell(0, "StaleA"), textCell(2, "10") }),
        upsertRow("Players", "x:11", { textCell(0, "StaleB"), textCell(2, "11") })
    });
    ASSERT_TRUE(source::applyChangeSet(*dataset, stale, true, true).has_value());

    auto row10 = table->getRow("x:10");
    ASSERT_TRUE(row10.has_value());
    EXPECT_EQ(row10->at("name"), "A2");
    EXPECT_EQ(row10->at("count"), "10");
    auto row11 = table->getRow("x:11");
    ASSERT_TRUE(row11.has_value());
    EXPECT_EQ(row11->at("name"), "B");
    EXPECT_EQ(row11->at("count"), "11");

    auto cells = journal::listCellVersions(store, "Players");
    ASSERT_TRUE(cells.has_value());
    auto found = cells->find("x:10");
    ASSERT_NE(found, cells->end());
    long long nameVersion = 0;
    long long countVersion = 0;
    for (auto const& [slot, version] : found->second) {
        if (slot == 0)
            nameVersion = version.wall;
        if (slot == 1)
            countVersion = version.wall;
    }
    EXPECT_EQ(nameVersion, 6000);
    EXPECT_EQ(countVersion, 5000);
}

TEST(SyncStorageTest, BatchVersionPreloadAppliesMultipleTimeFoldRows) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("batch-preload-tf", 1);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto fold = TimeFold::open(*env.repo, "WalletOutDaily", TimeBucket::Day);
    ASSERT_TRUE(fold.has_value()) << fold.error().message();

    std::int64_t bucket = fold->bucketStart(0);
    std::string keyG = "1:g:" + std::to_string(bucket);
    std::string keyH = "1:h:" + std::to_string(bucket);
    auto makeFoldRow = [&](std::string key, std::int64_t sum, std::int64_t minValue, std::int64_t maxValue) {
        RowChange row;
        row.table = timeFoldTable("WalletOutDaily");
        row.key = std::move(key);
        row.kind = ChangeKind::Upsert;
        row.cells = {
            BlockProp{ 0, PayloadType::Int, bucket, 0.0, {} },
            BlockProp{ 1, PayloadType::Int, 2, 0.0, {} },
            BlockProp{ 2, PayloadType::Int, sum, 0.0, {} },
            BlockProp{ 3, PayloadType::Int, minValue, 0.0, {} },
            BlockProp{ 4, PayloadType::Int, maxValue, 0.0, {} }
        };
        return row;
    };
    auto first = makeChange(2, 1, 5000, {
        makeFoldRow(keyG, 30, 10, 20),
        makeFoldRow(keyH, 70, 30, 40)
    });
    ASSERT_TRUE(source::applyChangeSet(*dataset, first, true, true).has_value());

    auto valueG = fold->get("g", 0);
    ASSERT_TRUE(valueG.has_value()) << valueG.error().message();
    EXPECT_EQ(valueG->count, 2);
    EXPECT_EQ(valueG->sum, 30);
    auto valueH = fold->get("h", 0);
    ASSERT_TRUE(valueH.has_value()) << valueH.error().message();
    EXPECT_EQ(valueH->sum, 70);

    auto stale = makeChange(2, 2, 4000, {
        makeFoldRow(keyG, 99, 1, 99),
        makeFoldRow(keyH, 99, 1, 99)
    });
    ASSERT_TRUE(source::applyChangeSet(*dataset, stale, true, true).has_value());
    auto afterStaleG = fold->get("g", 0);
    ASSERT_TRUE(afterStaleG.has_value());
    EXPECT_EQ(afterStaleG->sum, 30);
    auto afterStaleH = fold->get("h", 0);
    ASSERT_TRUE(afterStaleH.has_value());
    EXPECT_EQ(afterStaleH->sum, 70);
}

TEST(SyncStorageTest, PolicyLocalOnlySkipsCaptureAndRejectsRemote) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("policy-local", 1, 2);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto& runtime = SyncRuntime::getInstance();
    runtime.setTablePolicy("testds", "Players", SyncTablePolicy::LocalOnly);
    EXPECT_EQ(runtime.tablePolicy("testds", "Players"), SyncTablePolicy::LocalOnly);

    SyncRuntime::getInstance().identities().record("uuid-local", "7001", "Local", true);
    ASSERT_TRUE(table->set("uuid-local", Col::name, std::string("Local")).has_value());
    auto extents = journal::journalExtents(store);
    ASSERT_TRUE(extents.has_value());
    EXPECT_TRUE(extents->empty());
    auto cells = journal::listCellVersions(store, "Players");
    ASSERT_TRUE(cells.has_value());
    EXPECT_TRUE(cells->empty());

    auto before = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 5000, {
            upsertRow("Players", "x:1", { textCell(0, "Remote"), textCell(2, "1") })
        }),
        true, true
    ).has_value());
    auto after = runtime.metrics();
    EXPECT_EQ(after.policyRejected, before.policyRejected + 1);
    EXPECT_EQ(after.applyRows, before.applyRows);
    auto present = table->has("x:1");
    ASSERT_TRUE(present.has_value());
    EXPECT_FALSE(present.value());
}

TEST(SyncStorageTest, PolicySingleWriterRejectsNonOwnerAndExplainRow) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("policy-single", 1, 2);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto& runtime = SyncRuntime::getInstance();
    runtime.setTablePolicy("testds", "Players", SyncTablePolicy::SingleWriter);
    EXPECT_EQ(runtime.tableOwner("testds"), 1u);

    auto beforeRejected = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 5000, {
            upsertRow("Players", "x:2", { textCell(0, "Remote"), textCell(2, "2") })
        }),
        true, true
    ).has_value());
    auto afterRejected = runtime.metrics();
    EXPECT_EQ(afterRejected.policyRejected, beforeRejected.policyRejected + 1);
    EXPECT_EQ(afterRejected.applyRows, beforeRejected.applyRows);
    auto rejectedRow = table->has("x:2");
    ASSERT_TRUE(rejectedRow.has_value());
    EXPECT_FALSE(rejectedRow.value());

    auto beforeOwner = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 1, 5100, {
            upsertRow("Players", "x:1", { textCell(0, "Owner"), textCell(2, "1") })
        }),
        true, true
    ).has_value());
    auto afterOwner = runtime.metrics();
    EXPECT_EQ(afterOwner.applyRows, beforeOwner.applyRows + 1);
    auto ownerRow = table->getRow("x:1");
    ASSERT_TRUE(ownerRow.has_value());
    EXPECT_EQ(ownerRow->at("name"), "Owner");

    auto explained = runtime.explainRow("testds", "Players", "x:1");
    ASSERT_TRUE(explained.has_value()) << explained.error().message();
    EXPECT_FALSE(explained->tombstone);
    bool foundName = false;
    for (auto const& column : explained->columns) {
        if (column.column != "name")
            continue;
        foundName = true;
        EXPECT_EQ(column.value, "Owner");
        EXPECT_TRUE(column.hasVersion);
        EXPECT_EQ(column.version.wall, 5100);
        EXPECT_EQ(column.version.node, 1u);
    }
    EXPECT_TRUE(foundName);

    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 2, 5200, { deleteRow("Players", "x:1") }),
        true, true
    ).has_value());
    auto tomb = runtime.explainRow("testds", "Players", "x:1");
    ASSERT_TRUE(tomb.has_value()) << tomb.error().message();
    EXPECT_TRUE(tomb->tombstone);
    ASSERT_TRUE(tomb->tombstoneVersion.has_value());
    EXPECT_EQ(tomb->tombstoneVersion->wall, 5200);

    auto metrics = runtime.metrics();
    ASSERT_FALSE(metrics.datasets.empty());
    auto const& item = metrics.datasets.front();
    EXPECT_EQ(item.name, "testds");
    EXPECT_GT(item.cellRows, 0u);
    EXPECT_GT(item.journalEntries, 0u);
    auto text = runtime.diagnostics();
    EXPECT_NE(text.find("applyRows="), std::string::npos);
    EXPECT_NE(text.find("dataset testds"), std::string::npos);
}

TEST(SyncStorageTest, PolicyKeyOwnerEnforcesPerKeyWriter) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;

    sync_test_support::Env env("policy-keyowner", 1, 2);
    ASSERT_TRUE(env.repo != nullptr) << env.error;
    auto& store = env.repo->store();
    auto* dataset = SyncRuntime::getInstance().dataset("testds");
    ASSERT_NE(dataset, nullptr);
    auto table = Table::open(store, "Players");
    ASSERT_TRUE(table.has_value()) << table.error().message();
    auto& runtime = SyncRuntime::getInstance();
    runtime.setTablePolicy("testds", "Players", SyncTablePolicy::KeyOwner);

    std::string ownedBy1;
    std::string ownedBy2;
    for (int i = 1; i <= 500 && (ownedBy1.empty() || ownedBy2.empty()); ++i) {
        auto key = "x:" + std::to_string(9000 + i);
        auto owner = runtime.rowOwner("testds", "Players", key);
        if (owner == 1 && ownedBy1.empty())
            ownedBy1 = key;
        if (owner == 2 && ownedBy2.empty())
            ownedBy2 = key;
    }
    ASSERT_FALSE(ownedBy1.empty());
    ASSERT_FALSE(ownedBy2.empty());

    auto beforeAccept = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 6000, {
            upsertRow("Players", ownedBy2, {
                textCell(0, "OwnedByTwo"), textCell(2, ownedBy2.substr(2))
            })
        }),
        true, true
    ).has_value());
    auto afterAccept = runtime.metrics();
    EXPECT_EQ(afterAccept.policyRejected, beforeAccept.policyRejected);
    EXPECT_EQ(afterAccept.applyRows, beforeAccept.applyRows + 1);
    auto accepted = table->getRow(ownedBy2);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(accepted->at("name"), "OwnedByTwo");

    auto beforeWrong = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(1, 1, 7000, {
            upsertRow("Players", ownedBy2, {
                textCell(0, "Hijack"), textCell(2, ownedBy2.substr(2))
            })
        }),
        true, true
    ).has_value());
    auto afterWrong = runtime.metrics();
    EXPECT_EQ(afterWrong.policyRejected, beforeWrong.policyRejected + 1);
    EXPECT_EQ(afterWrong.applyRows, beforeWrong.applyRows);
    EXPECT_EQ(table->getRow(ownedBy2)->at("name"), "OwnedByTwo");

    auto beforeForeignKey = runtime.metrics();
    ASSERT_TRUE(source::applyChangeSet(
        *dataset,
        makeChange(2, 1, 7100, {
            upsertRow("Players", ownedBy1, {
                textCell(0, "WrongOwner"), textCell(2, ownedBy1.substr(2))
            })
        }),
        true, true
    ).has_value());
    auto afterForeignKey = runtime.metrics();
    EXPECT_EQ(afterForeignKey.policyRejected, beforeForeignKey.policyRejected + 1);
    EXPECT_EQ(afterForeignKey.applyRows, beforeForeignKey.applyRows);
    EXPECT_FALSE(table->has(ownedBy1).value());

    auto xuid1 = ownedBy1.substr(2);
    auto xuid2 = ownedBy2.substr(2);
    SyncRuntime::getInstance().identities().record("uuid-own-1", xuid1, "Own1", true);
    SyncRuntime::getInstance().identities().record("uuid-own-2", xuid2, "Own2", true);

    auto denied = table->set("uuid-own-2", Col::name, std::string("LocalDenied"));
    EXPECT_FALSE(denied.has_value());
    EXPECT_FALSE(table->has("uuid-own-2").value());

    auto allowed = table->set("uuid-own-1", Col::name, std::string("LocalAllowed"));
    ASSERT_TRUE(allowed.has_value()) << allowed.error().message();
    auto local = table->getRow("uuid-own-1");
    ASSERT_TRUE(local.has_value());
    EXPECT_EQ(local->at("name"), "LocalAllowed");
}

TEST(SyncStorageTest, SyncConfigValidationChecksDiagnosticsAndPolicies) {
    using namespace LOICollection::data::sync;

    SyncConfig config;
    config.enabled = true;
    config.nodeId = 1;
    config.bindAddress = "127.0.0.1";
    config.port = 24457;
    config.secret = "0123456789abcdef0123456789abcdef";
    config.nodes.push_back(SyncNodeConfig{ 1, "127.0.0.1", 24457 });
    ASSERT_TRUE(config.validate().has_value());
    config.diagnostics.intervalSeconds = 0;
    EXPECT_FALSE(config.validate().has_value());
    config.diagnostics.intervalSeconds = 60;
    config.diagnostics.alertThrottleSeconds = -1;
    EXPECT_FALSE(config.validate().has_value());
    config.diagnostics.alertThrottleSeconds = 300;
    config.tablePolicies.push_back(SyncTablePolicyConfig{ "", "Players", SyncTablePolicy::Lww });
    EXPECT_FALSE(config.validate().has_value());
    config.tablePolicies.clear();
    config.tablePolicies.push_back(SyncTablePolicyConfig{ "testds", "Players", SyncTablePolicy::SingleWriter });
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncStorageTest, ServiceStartStopJoinsAndTwoNodeTwoDatasetConverges) {
    using namespace LOICollection::data;
    using namespace LOICollection::data::sync;
    using namespace sync_test_support;
    namespace fs = std::filesystem;

    auto root = fs::temp_directory_path() / "loicollectiona-sync-two-node";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    auto makeConfig = [&](NodeId id) {
        SyncConfig config;
        config.enabled = true;
        config.nodeId = id;
        config.bindAddress = "127.0.0.1";
        config.port = static_cast<std::uint16_t>(24600 + id);
        config.secret = "0123456789abcdef0123456789abcdef";
        config.nodes = {
            SyncNodeConfig{ 1, "127.0.0.1", 24601 },
            SyncNodeConfig{ 2, "127.0.0.1", 24602 }
        };
        config.datasets = { "alpha", "beta" };
        config.diagnostics.intervalSeconds = 60;
        return config;
    };

    std::vector<ChangeSet> alphaFrom1;
    std::vector<ChangeSet> betaFrom1;
    {
        auto& runtime = SyncRuntime::getInstance();
        runtime.shutdown();
        ASSERT_TRUE(runtime.configure(makeConfig(1), root / "node1").has_value());
        auto openedA = BlockRepository::open((root / "node1" / "alpha.db").string(), 2);
        ASSERT_TRUE(openedA.has_value()) << openedA.error().message();
        auto repoA = std::move(*openedA);
        auto openedB = BlockRepository::open((root / "node1" / "beta.db").string(), 2);
        ASSERT_TRUE(openedB.has_value()) << openedB.error().message();
        auto repoB = std::move(*openedB);
        auto tableA = Table::open(repoA->store(), "Players");
        ASSERT_TRUE(tableA.has_value()) << tableA.error().message();
        auto tableB = Table::open(repoB->store(), "Records");
        ASSERT_TRUE(tableB.has_value()) << tableB.error().message();
        auto started = runtime.start();
        ASSERT_TRUE(started.has_value()) << started.error().message();
        ASSERT_TRUE(runtime.running());
        SyncRuntime::getInstance().identities().record("uuid-a1", "8001", "Alpha", true);
        SyncRuntime::getInstance().identities().record("uuid-b1", "8002", "Beta", true);
        ASSERT_TRUE(tableA->set("uuid-a1", Col::name, std::string("Alpha")).has_value());
        ASSERT_TRUE(tableB->set("uuid-b1", Col::name, std::string("Beta")).has_value());
        runtime.stop();
        EXPECT_FALSE(runtime.running());
        auto aLog = journal::readJournal(repoA->store(), 1, 1, 16, 64);
        ASSERT_TRUE(aLog.has_value());
        alphaFrom1 = std::move(*aLog);
        auto bLog = journal::readJournal(repoB->store(), 1, 1, 16, 64);
        ASSERT_TRUE(bLog.has_value());
        betaFrom1 = std::move(*bLog);
        ASSERT_FALSE(alphaFrom1.empty());
        ASSERT_FALSE(betaFrom1.empty());
        repoA.reset();
        repoB.reset();
        runtime.shutdown();
    }

    std::vector<ChangeSet> alphaFrom2;
    std::vector<ChangeSet> betaFrom2;
    {
        auto& runtime = SyncRuntime::getInstance();
        runtime.shutdown();
        ASSERT_TRUE(runtime.configure(makeConfig(2), root / "node2").has_value());
        auto openedA = BlockRepository::open((root / "node2" / "alpha.db").string(), 2);
        ASSERT_TRUE(openedA.has_value()) << openedA.error().message();
        auto repoA = std::move(*openedA);
        auto openedB = BlockRepository::open((root / "node2" / "beta.db").string(), 2);
        ASSERT_TRUE(openedB.has_value()) << openedB.error().message();
        auto repoB = std::move(*openedB);
        auto tableA = Table::open(repoA->store(), "Players");
        ASSERT_TRUE(tableA.has_value()) << tableA.error().message();
        auto tableB = Table::open(repoB->store(), "Records");
        ASSERT_TRUE(tableB.has_value()) << tableB.error().message();
        auto* datasetA = runtime.dataset("alpha");
        auto* datasetB = runtime.dataset("beta");
        ASSERT_NE(datasetA, nullptr);
        ASSERT_NE(datasetB, nullptr);
        for (auto const& changeSet : alphaFrom1) {
            auto applied = source::applyChangeSet(*datasetA, changeSet, true, true);
            ASSERT_TRUE(applied.has_value()) << applied.error().message();
        }
        for (auto const& changeSet : betaFrom1) {
            auto applied = source::applyChangeSet(*datasetB, changeSet, true, true);
            ASSERT_TRUE(applied.has_value()) << applied.error().message();
        }
        auto rowA = tableA->getRow("x:8001");
        ASSERT_TRUE(rowA.has_value());
        EXPECT_EQ(rowA->at("name"), "Alpha");
        auto rowB = tableB->getRow("x:8002");
        ASSERT_TRUE(rowB.has_value());
        EXPECT_EQ(rowB->at("name"), "Beta");
        SyncRuntime::getInstance().identities().record("uuid-a2", "8003", "Alpha2", true);
        SyncRuntime::getInstance().identities().record("uuid-b2", "8004", "Beta2", true);
        ASSERT_TRUE(tableA->set("uuid-a2", Col::name, std::string("Alpha2")).has_value());
        ASSERT_TRUE(tableB->set("uuid-b2", Col::name, std::string("Beta2")).has_value());
        auto aLog = journal::readJournal(repoA->store(), 2, 1, 16, 64);
        ASSERT_TRUE(aLog.has_value());
        alphaFrom2 = std::move(*aLog);
        auto bLog = journal::readJournal(repoB->store(), 2, 1, 16, 64);
        ASSERT_TRUE(bLog.has_value());
        betaFrom2 = std::move(*bLog);
        ASSERT_FALSE(alphaFrom2.empty());
        ASSERT_FALSE(betaFrom2.empty());
        repoA.reset();
        repoB.reset();
        runtime.shutdown();
    }

    {
        auto& runtime = SyncRuntime::getInstance();
        runtime.shutdown();
        ASSERT_TRUE(runtime.configure(makeConfig(1), root / "node1").has_value());
        auto openedA = BlockRepository::open((root / "node1" / "alpha.db").string(), 2);
        ASSERT_TRUE(openedA.has_value()) << openedA.error().message();
        auto repoA = std::move(*openedA);
        auto openedB = BlockRepository::open((root / "node1" / "beta.db").string(), 2);
        ASSERT_TRUE(openedB.has_value()) << openedB.error().message();
        auto repoB = std::move(*openedB);
        auto tableA = Table::open(repoA->store(), "Players");
        ASSERT_TRUE(tableA.has_value()) << tableA.error().message();
        auto tableB = Table::open(repoB->store(), "Records");
        ASSERT_TRUE(tableB.has_value()) << tableB.error().message();
        auto* datasetA = runtime.dataset("alpha");
        auto* datasetB = runtime.dataset("beta");
        ASSERT_NE(datasetA, nullptr);
        ASSERT_NE(datasetB, nullptr);
        for (auto const& changeSet : alphaFrom2) {
            auto applied = source::applyChangeSet(*datasetA, changeSet, true, true);
            ASSERT_TRUE(applied.has_value()) << applied.error().message();
        }
        for (auto const& changeSet : betaFrom2) {
            auto applied = source::applyChangeSet(*datasetB, changeSet, true, true);
            ASSERT_TRUE(applied.has_value()) << applied.error().message();
        }
        auto rowA = tableA->getRow("x:8003");
        ASSERT_TRUE(rowA.has_value());
        EXPECT_EQ(rowA->at("name"), "Alpha2");
        auto rowB = tableB->getRow("x:8004");
        ASSERT_TRUE(rowB.has_value());
        EXPECT_EQ(rowB->at("name"), "Beta2");
        auto rowOldA = tableA->getRow("uuid-a1");
        ASSERT_TRUE(rowOldA.has_value());
        EXPECT_EQ(rowOldA->at("name"), "Alpha");
        repoA.reset();
        repoB.reset();
        runtime.shutdown();
    }
    fs::remove_all(root, ec);
}
