#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/json/JsonStorage.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/JsonSyncSource.h"
#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace json_sync_test_support {
    inline BlockProp jsIntCell(std::int32_t key, std::int64_t value) {
        return BlockProp{ key, PayloadType::Int, value, 0.0, {} };
    }

    inline BlockProp jsTextCell(std::int32_t key, std::string value) {
        return BlockProp{ key, PayloadType::Text, 0, 0.0, std::move(value) };
    }

    inline LOICollection::data::sync::RowChange jsUpsertRow(
        std::string table, std::string key, std::int64_t tag, std::string const& val
    ) {
        LOICollection::data::sync::RowChange row;
        row.table = std::move(table);
        row.key = std::move(key);
        row.kind = LOICollection::data::sync::ChangeKind::Upsert;
        row.cells.push_back(jsIntCell(0, tag));
        row.cells.push_back(jsTextCell(1, tag <= 2 ? val : std::string{}));
        return row;
    }

    inline LOICollection::data::sync::RowChange jsDeleteRow(std::string table, std::string key) {
        LOICollection::data::sync::RowChange row;
        row.table = std::move(table);
        row.key = std::move(key);
        row.kind = LOICollection::data::sync::ChangeKind::Delete;
        return row;
    }

    inline LOICollection::data::sync::ChangeSet jsMakeChangeSet(
        LOICollection::data::sync::OriginId origin,
        LOICollection::data::sync::Seq seq,
        std::int64_t wall,
        std::vector<LOICollection::data::sync::RowChange> rows
    ) {
        LOICollection::data::sync::ChangeSet cs;
        cs.origin = origin;
        cs.seq = seq;
        cs.hlc = LOICollection::data::sync::Hlc{ wall, 0 };
        cs.rows = std::move(rows);
        return cs;
    }

    inline std::vector<LOICollection::data::sync::RowChange> jsReadAllJournalRows(
        LOICollection::data::sync::ISyncSource& source,
        LOICollection::data::sync::DatasetState& dataset,
        LOICollection::data::sync::OriginId origin
    ) {
        std::vector<LOICollection::data::sync::RowChange> out;
        auto extents = source.journalExtents(dataset);
        if (!extents.has_value())
            return out;
        for (auto const& extent : extents.value()) {
            if (extent.origin != origin)
                continue;
            auto journal = source.readJournal(
                dataset, origin, extent.minSeq, extent.maxSeq, 10000
            );
            if (!journal.has_value())
                continue;
            for (auto const& cs : journal.value())
                for (auto const& row : cs.rows)
                    out.push_back(row);
        }
        return out;
    }

    inline std::size_t jsCountJournalEntries(
        LOICollection::data::sync::ISyncSource& source,
        LOICollection::data::sync::DatasetState& dataset,
        LOICollection::data::sync::OriginId origin
    ) {
        auto extents = source.journalExtents(dataset);
        if (!extents.has_value())
            return 0;
        std::size_t total = 0;
        for (auto const& extent : extents.value()) {
            if (extent.origin != origin)
                continue;
            auto journal = source.readJournal(
                dataset, origin, extent.minSeq, extent.maxSeq, 10000
            );
            if (journal.has_value())
                total += journal.value().size();
        }
        return total;
    }

    inline ll::Expected<std::vector<LOICollection::data::sync::RowChange>> jsSnapshotAll(
        LOICollection::data::sync::ISyncSource& source,
        LOICollection::data::sync::DatasetState& dataset,
        LOICollection::data::sync::OriginId origin,
        std::size_t pageSize = 64
    ) {
        std::vector<LOICollection::data::sync::RowChange> out;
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

    inline bool jsHasArrayItem(nlohmann::ordered_json const& arr, std::string const& item) {
        if (!arr.is_array())
            return false;
        for (auto const& elem : arr)
            if (elem.is_string() && elem.get<std::string>() == item)
                return true;
        return false;
    }

    struct JsonSyncEnv {
        std::filesystem::path dir;
        std::shared_ptr<LOICollection::data::sync::JsonSyncSource> source;
        std::string error;

        explicit JsonSyncEnv(std::string const& tag, LOICollection::data::sync::NodeId nodeId = 1) {
            auto& runtime = LOICollection::data::sync::SyncRuntime::getInstance();
            runtime.shutdown();

            std::error_code ec;
            dir = std::filesystem::temp_directory_path()
                / ("loicollectiona-jsonsync-" + tag + "-" + std::to_string(nodeId));
            std::filesystem::remove_all(dir, ec);
            std::filesystem::create_directories(dir, ec);

            LOICollection::data::sync::SyncConfig config;
            config.enabled = true;
            config.nodeId = nodeId;
            config.bindAddress = "127.0.0.1";
            config.port = static_cast<std::uint16_t>(24700 + nodeId);
            config.secret = "0123456789abcdef0123456789abcdef";
            config.nodes.clear();
            config.nodes.push_back(LOICollection::data::sync::SyncNodeConfig{
                nodeId, "127.0.0.1", static_cast<std::uint16_t>(24700 + nodeId)
            });
            config.datasets = {
                "json:cdk", "json:notice", "json:script", "json:playerdata"
            };

            auto configured = runtime.configure(config, dir);
            if (!configured.has_value()) {
                error = configured.error().message();
                return;
            }

            source = std::static_pointer_cast<LOICollection::data::sync::JsonSyncSource>(
                LOICollection::data::sync::SyncRuntime::getInstance().sources().source("json")
            );
            if (!source)
                error = "json sync source is not registered";
        }

        ~JsonSyncEnv() {
            source.reset();
            LOICollection::data::sync::SyncRuntime::getInstance().shutdown();
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }

        LOICollection::data::sync::DatasetState* dataset(std::string const& name) {
            return LOICollection::data::sync::SyncRuntime::getInstance().dataset(name);
        }
    };
}

TEST(JsonDatasetSyncTest, CdkLocalDiffAndJournalTrim) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("cdk-diff", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:cdk");
    ASSERT_NE(ds, nullptr);
    env.source->prepareDataset(*ds);

    auto path = env.dir / "config" / "cdk.json";
    auto storage = std::make_shared<JsonStorage>(path);
    jsonhook::trackFile(storage.get(), "json:cdk", "cdk.json");
    ASSERT_TRUE(storage->load().has_value());

    nlohmann::ordered_json entry = {
        { "personal", false },
        { "player", nlohmann::ordered_json::array() },
        { "player_xuid", nlohmann::ordered_json::array() },
        { "scores", { { "coins", 1 } } }
    };
    storage->set("code1", entry);
    ASSERT_TRUE(storage->save().has_value());

    auto journalRows = jsReadAllJournalRows(*env.source, *ds, 1);
    ASSERT_FALSE(journalRows.empty());
    for (auto const& row : journalRows)
        EXPECT_EQ(row.table, "cdk.json");
    ASSERT_EQ(storage->get().at("code1").at("player_xuid").size(), 0u);

    storage->remove("code1");
    ASSERT_TRUE(storage->save().has_value());
    EXPECT_FALSE(storage->has("code1"));

    auto extents = env.source->journalExtents(*ds);
    ASSERT_TRUE(extents.has_value());
    ASSERT_FALSE(extents->empty());
    EXPECT_EQ((*extents)[0].origin, 1u);

    auto snap = jsSnapshotAll(*env.source, *ds, 1);
    ASSERT_TRUE(snap.has_value());
    bool foundTombstone = false;
    for (auto const& row : *snap)
        if (row.kind == ChangeKind::Delete)
            foundTombstone = true;
    EXPECT_TRUE(foundTombstone);

    auto appliedBefore = env.source->listApplied(*ds);
    ASSERT_TRUE(appliedBefore.has_value());
    ASSERT_TRUE(env.source->trimJournal(*ds, 1, 1000000).has_value());
    EXPECT_EQ(jsCountJournalEntries(*env.source, *ds, 1), 0u);
}

TEST(JsonDatasetSyncTest, CdkConcurrentRedemptionSetUnion) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("cdk-union", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:cdk");
    ASSERT_NE(ds, nullptr);

    auto storage = std::make_shared<JsonStorage>(env.dir / "cfg" / "cdk.json");
    jsonhook::trackFile(storage.get(), "json:cdk", "cdk.json");
    ASSERT_TRUE(storage->load().has_value());

    nlohmann::ordered_json entry = {
        { "personal", false },
        { "player", nlohmann::ordered_json::array() },
        { "player_xuid", nlohmann::ordered_json::array() },
        { "item", nlohmann::ordered_json::array({ nlohmann::ordered_json{ { "id", "stone" } } }) }
    };
    storage->set("gift", entry);
    ASSERT_TRUE(storage->save().has_value());

    nlohmann::ordered_json updated = storage->get().at("gift");
    updated["player"].push_back("uuidA");
    updated["player_xuid"].push_back("xuidA");
    storage->set("gift", updated);
    ASSERT_TRUE(storage->save().has_value());

    Seq appliedRemote = 0;
    auto appliedRes = env.source->readApplied(*ds, 2);
    ASSERT_TRUE(appliedRes.has_value());
    appliedRemote = appliedRes.value();

    std::vector<RowChange> remoteRows;
    remoteRows.push_back(jsUpsertRow("cdk.json", "/gift/player/uuidB", 2, nlohmann::ordered_json("uuidB").dump()));
    remoteRows.push_back(jsUpsertRow("cdk.json", "/gift/player_xuid/xuidB", 2, nlohmann::ordered_json("xuidB").dump()));
    auto cs = jsMakeChangeSet(2, appliedRemote + 1, HlcClock::nowMilliseconds() + 1000000, remoteRows);
    ASSERT_TRUE(env.source->applyBatch(*ds, cs, true, true).has_value());

    auto merged = storage->get();
    ASSERT_TRUE(merged.contains("gift"));
    auto players = merged.at("gift").at("player");
    auto xuids = merged.at("gift").at("player_xuid");
    EXPECT_EQ(players.size(), 2u);
    EXPECT_EQ(xuids.size(), 2u);
    EXPECT_TRUE(jsHasArrayItem(players, "uuidA"));
    EXPECT_TRUE(jsHasArrayItem(players, "uuidB"));
    EXPECT_TRUE(jsHasArrayItem(xuids, "xuidA"));
    EXPECT_TRUE(jsHasArrayItem(xuids, "xuidB"));

    ASSERT_TRUE(env.source->applyBatch(*ds, cs, true, true).has_value());
    EXPECT_EQ(jsCountJournalEntries(*env.source, *ds, 2), 1u);

    auto beforeSaveRows = jsReadAllJournalRows(*env.source, *ds, 1).size();
    ASSERT_TRUE(storage->save().has_value());
    auto afterSaveRows = jsReadAllJournalRows(*env.source, *ds, 1).size();
    EXPECT_EQ(beforeSaveRows, afterSaveRows);
}

TEST(JsonDatasetSyncTest, InvalidRowsSkippedWithoutBlockingSeq) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("invalid-rows", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:notice");
    ASSERT_NE(ds, nullptr);

    std::vector<RowChange> mixed;
    mixed.push_back(jsUpsertRow("wrong.json", "/a", 0, "1"));
    mixed.push_back(jsUpsertRow("notice.json", std::string("bad\0key", 7), 0, "1"));
    mixed.push_back(jsUpsertRow("notice.json", "/badtag", 99, "1"));
    mixed.push_back(jsUpsertRow("notice.json", "/badjson", 0, "{not-json"));
    mixed.push_back(jsUpsertRow("notice.json", "/huge", 0, std::string(static_cast<std::size_t>(2u << 20), 'x')));
    mixed.push_back(jsUpsertRow("notice.json", "/ok", 0, nlohmann::ordered_json(42).dump()));

    auto cs1 = jsMakeChangeSet(2, 1, 5000, mixed);
    ASSERT_TRUE(env.source->applyBatch(*ds, cs1, true, true).has_value());

    auto applied = env.source->readApplied(*ds, 2);
    ASSERT_TRUE(applied.has_value());
    EXPECT_EQ(applied.value(), 1u);

    auto extentRows = jsReadAllJournalRows(*env.source, *ds, 2);
    ASSERT_EQ(extentRows.size(), 6u);
    EXPECT_EQ(extentRows.back().key, "/ok");

    auto cells = jsSnapshotAll(*env.source, *ds, 2);
    ASSERT_TRUE(cells.has_value());
    ASSERT_EQ(cells->size(), 1u);
    EXPECT_EQ((*cells)[0].key, "/ok");

    auto cs2 = jsMakeChangeSet(2, 2, 5001, {
        jsUpsertRow("notice.json", "/next", 0, nlohmann::ordered_json("fine").dump())
    });
    ASSERT_TRUE(env.source->applyBatch(*ds, cs2, true, true).has_value());
    auto applied2 = env.source->readApplied(*ds, 2);
    ASSERT_TRUE(applied2.has_value());
    EXPECT_EQ(applied2.value(), 2u);
}

TEST(JsonDatasetSyncTest, SnapshotServesOnlyRequestedOriginWithVersions) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("snapshot-origin", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:notice");
    ASSERT_NE(ds, nullptr);

    auto firstSet = jsMakeChangeSet(1, 1, 5000, {
        jsUpsertRow("notice.json", "/one", 0, nlohmann::ordered_json(1).dump())
    });
    ASSERT_TRUE(env.source->applyBatch(*ds, firstSet, false, true).has_value());
    auto secondSet = jsMakeChangeSet(2, 1, 5001, {
        jsUpsertRow("notice.json", "/two", 0, nlohmann::ordered_json(2).dump())
    });
    ASSERT_TRUE(env.source->applyBatch(*ds, secondSet, false, true).has_value());

    auto first = jsSnapshotAll(*env.source, *ds, 1);
    ASSERT_TRUE(first.has_value());
    ASSERT_EQ(first->size(), 1u);
    EXPECT_EQ((*first)[0].key, "/one");
    EXPECT_EQ((*first)[0].origin, 1u);
    EXPECT_EQ((*first)[0].hlc.wall, 5000);
    ASSERT_EQ((*first)[0].versions.size(), (*first)[0].cells.size());
    for (auto const& version : (*first)[0].versions) {
        EXPECT_EQ(version.node, 1u);
        EXPECT_EQ(version.wall, 5000);
    }

    auto second = jsSnapshotAll(*env.source, *ds, 2);
    ASSERT_TRUE(second.has_value());
    ASSERT_EQ(second->size(), 1u);
    EXPECT_EQ((*second)[0].key, "/two");
    EXPECT_EQ((*second)[0].origin, 2u);
    ASSERT_EQ((*second)[0].versions.size(), (*second)[0].cells.size());
    for (auto const& version : (*second)[0].versions) {
        EXPECT_EQ(version.node, 2u);
        EXPECT_EQ(version.wall, 5001);
    }

    auto none = jsSnapshotAll(*env.source, *ds, 3);
    ASSERT_TRUE(none.has_value());
    EXPECT_TRUE(none->empty());
}

TEST(JsonDatasetSyncTest, SnapshotAndAppliedWatermarksConverge) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("snapshot-src", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:script");
    ASSERT_NE(ds, nullptr);

    JsonSyncSource replica;
    ASSERT_TRUE(replica.open(env.dir / "replica" / "sync" / "json_sync.db").has_value());
    DatasetState dsReplica;
    dsReplica.name = "json:script";
    dsReplica.kind = "json";
    replica.prepareDataset(dsReplica);

    auto storage = std::make_shared<JsonStorage>(env.dir / "script" / "storage" / "script-main.json");
    jsonhook::trackScript(storage.get(), "storage/script-main.json");
    ASSERT_TRUE(storage->load().has_value());

    storage->set("level", 3);
    storage->set("nested", nlohmann::ordered_json{ { "arr", { 1, 2, 3 } }, { "flag", true } });
    ASSERT_TRUE(storage->save().has_value());

    storage->remove("level");
    storage->set("nested", nlohmann::ordered_json{ { "flag", false } });
    ASSERT_TRUE(storage->save().has_value());

    auto localJournal = env.source->readJournal(*ds, 1, 1, 10000, 1000);
    ASSERT_TRUE(localJournal.has_value());
    ASSERT_FALSE(localJournal->empty());
    for (auto const& cs : localJournal.value())
        ASSERT_TRUE(replica.applyBatch(dsReplica, cs, true, true).has_value());

    auto snapA = jsSnapshotAll(*env.source, *ds, 1);
    auto snapB = jsSnapshotAll(replica, dsReplica, 1);
    ASSERT_TRUE(snapA.has_value());
    ASSERT_TRUE(snapB.has_value());
    EXPECT_EQ(snapA->size(), snapB->size());

    std::ifstream inA(env.dir / "script" / "storage" / "script-main.json", std::ios::binary);
    ASSERT_TRUE(inA.is_open());
    std::string textA((std::istreambuf_iterator<char>(inA)), std::istreambuf_iterator<char>());
    auto diskA = nlohmann::ordered_json::parse(textA, nullptr, false);
    auto diskBPath = env.dir / "replica" / "script" / "storage" / "script-main.json";
    ASSERT_TRUE(std::filesystem::exists(diskBPath));
    std::ifstream inB(diskBPath, std::ios::binary);
    std::string textB((std::istreambuf_iterator<char>(inB)), std::istreambuf_iterator<char>());
    auto diskB = nlohmann::ordered_json::parse(textB, nullptr, false);
    ASSERT_FALSE(diskA.is_discarded());
    ASSERT_FALSE(diskB.is_discarded());
    EXPECT_EQ(nlohmann::json(diskA), nlohmann::json(diskB));
    EXPECT_EQ(diskA.at("nested").at("flag"), false);
    EXPECT_FALSE(diskA.contains("level"));

    ASSERT_TRUE(env.source->writeAppliedBatch(*ds, { { 7, 10 }, { 8, 20 } }).has_value());
    ASSERT_TRUE(env.source->writeAppliedBatch(*ds, { { 7, 5 }, { 8, 25 } }).has_value());
    auto a7 = env.source->readApplied(*ds, 7);
    auto a8 = env.source->readApplied(*ds, 8);
    ASSERT_TRUE(a7.has_value() && a8.has_value());
    EXPECT_EQ(a7.value(), 10u);
    EXPECT_EQ(a8.value(), 25u);
}

TEST(JsonDatasetSyncTest, PlayerDataStashClaimAndFallbackMigration) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("playerdata", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:playerdata");
    ASSERT_NE(ds, nullptr);

    std::string const xuid = "1234567890123456";
    std::string const localUuid = "11111111-2222-3333-4444-555555555555";

    std::vector<RowChange> remoteRows = {
        jsUpsertRow("playerdata/x-" + xuid + "/script-abc.json", "", 3, ""),
        jsUpsertRow("playerdata/x-" + xuid + "/script-abc.json", "/coins", 0, nlohmann::ordered_json(50).dump()),
        jsUpsertRow("playerdata/x-" + xuid + "/script-abc.json", "/profile", 3, ""),
        jsUpsertRow("playerdata/x-" + xuid + "/script-abc.json", "/profile/lv", 0, nlohmann::ordered_json(3).dump())
    };
    auto cs = jsMakeChangeSet(2, 1, HlcClock::nowMilliseconds() + 500000, remoteRows);
    ASSERT_TRUE(env.source->applyBatch(*ds, cs, true, true).has_value());
    EXPECT_FALSE(SyncRuntime::getInstance().identities().localUuidOf(xuid).has_value());

    SyncRuntime::getInstance().identities().record(localUuid, xuid, "PlayerA", true);
    SyncRuntime::getInstance().claimPlayer(xuid, localUuid);

    auto targetPath = env.dir / "script" / "playerdata"
        / ("player-" + localUuid) / "script-abc.json";
    ASSERT_TRUE(std::filesystem::exists(targetPath));

    auto live = std::make_shared<JsonStorage>(targetPath);
    jsonhook::trackScript(live.get(), "playerdata/player-" + localUuid + "/script-abc.json");
    ASSERT_TRUE(live->load().has_value());
    EXPECT_EQ(live->get<int>("coins").value_or(0), 50);
    EXPECT_EQ(live->get_ptr<int>("/profile/lv").value_or(0), 3);

    live->set("coins", 80);
    ASSERT_TRUE(live->save().has_value());
    auto rows = jsReadAllJournalRows(*env.source, *ds, 1);
    bool foundCanonicalCoins = false;
    for (auto const& row : rows) {
        if (row.table == "playerdata/x-" + xuid + "/script-abc.json" && row.key == "/coins")
            foundCanonicalCoins = true;
        EXPECT_TRUE(row.table.starts_with("playerdata/x-") || row.table.starts_with("playerdata/l-"));
    }
    EXPECT_TRUE(foundCanonicalCoins);

    std::string const uuid2 = "99999999-8888-7777-6666-555555555555";
    auto localPath2 = env.dir / "script" / "playerdata" / ("player-" + uuid2) / "script-l.json";
    auto storage2 = std::make_shared<JsonStorage>(localPath2);
    jsonhook::trackScript(storage2.get(), "playerdata/player-" + uuid2 + "/script-l.json");
    ASSERT_TRUE(storage2->load().has_value());
    storage2->set("score", 7);
    ASSERT_TRUE(storage2->save().has_value());

    bool sawLocalFallback = false;
    for (auto const& row : jsReadAllJournalRows(*env.source, *ds, 1)) {
        if (row.table.starts_with("playerdata/l-1-") && row.table.ends_with("/script-l.json"))
            sawLocalFallback = true;
    }
    EXPECT_TRUE(sawLocalFallback);

    SyncRuntime::getInstance().identities().record(uuid2, "67890", "PlayerB", true);
    SyncRuntime::getInstance().claimPlayer("67890", uuid2);

    EXPECT_EQ(storage2->get<int>("score").value_or(0), 7);
    auto snap = jsSnapshotAll(*env.source, *ds, 1);
    ASSERT_TRUE(snap.has_value());
    bool foundCanonicalM = false;
    for (auto const& row : *snap) {
        if (row.kind == ChangeKind::Upsert && row.table == "playerdata/x-67890/script-l.json")
            foundCanonicalM = true;
    }
    EXPECT_TRUE(foundCanonicalM);
}

TEST(JsonDatasetSyncTest, SnapshotPaginationMatchesWhole) {
    using namespace LOICollection::data::sync;
    using namespace json_sync_test_support;

    JsonSyncEnv env("snapshot-pages", 1);
    ASSERT_TRUE(env.source != nullptr) << env.error;
    auto* ds = env.dataset("json:notice");
    ASSERT_NE(ds, nullptr);

    std::vector<RowChange> rows;
    for (int i = 1; i <= 5; ++i)
        rows.push_back(jsUpsertRow(
            "notice.json", "/k" + std::to_string(i), 0, nlohmann::ordered_json(i).dump()
        ));
    rows.push_back(jsDeleteRow("notice.json", "/k3"));
    rows.push_back(jsDeleteRow("notice.json", "/k5"));
    auto cs = jsMakeChangeSet(1, 1, 5000, rows);
    ASSERT_TRUE(env.source->applyBatch(*ds, cs, false, true).has_value());

    auto full = jsSnapshotAll(*env.source, *ds, 1, 100);
    ASSERT_TRUE(full.has_value()) << full.error().message();
    ASSERT_EQ(full->size(), 5u);
    EXPECT_EQ((*full)[0].key, "/k1");
    EXPECT_EQ((*full)[2].key, "/k3");
    EXPECT_EQ((*full)[2].kind, ChangeKind::Delete);
    EXPECT_EQ((*full)[4].key, "/k5");
    EXPECT_EQ((*full)[4].kind, ChangeKind::Delete);

    std::vector<std::size_t> sizes = { 1, 2, 3, 7 };
    for (std::size_t pageSize : sizes) {
        auto paged = jsSnapshotAll(*env.source, *ds, 1, pageSize);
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

    auto firstPage = env.source->snapshotPage(*ds, 1, "", 2);
    ASSERT_TRUE(firstPage.has_value());
    EXPECT_EQ(firstPage->rows.size(), 2u);
    EXPECT_FALSE(firstPage->nextKey.empty());
    auto emptyPage = env.source->snapshotPage(*ds, 99, "", 2);
    ASSERT_TRUE(emptyPage.has_value());
    EXPECT_TRUE(emptyPage->rows.empty());
    EXPECT_TRUE(emptyPage->nextKey.empty());
}
