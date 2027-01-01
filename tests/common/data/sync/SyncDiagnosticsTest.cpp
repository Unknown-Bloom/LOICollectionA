#include <cstdint>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "LOICollectionA/data/sync/SyncDiagnostics.h"

namespace sync_diagnostics_test {
    using namespace LOICollection::data::sync;

    SyncMetrics sampleMetrics() {
        SyncMetrics metrics;
        metrics.applyRows = 42;
        metrics.applySkipped = 5;
        metrics.staleRejected = 3;
        metrics.policyRejected = 2;
        metrics.journalTrimmed = 9;
        metrics.cellGcRows = 4;
        metrics.snapshotRowsSent = 11;
        metrics.snapshotRowsReceived = 7;
        metrics.verifyFailures = 1;
        metrics.rateLimited = 6;
        metrics.digestMismatches = 2;
        metrics.fenceAcquired = 8;
        metrics.fenceRejected = 1;
        metrics.fenceTimeouts = 0;
        metrics.lastApplyLagMs = 137;
        metrics.lwwOverwrites = 3;
        metrics.snapshotBytesSent = 4096;
        metrics.snapshotBytesReceived = 8192;
        metrics.repairThrottled = 7;

        DatasetMetrics dataset;
        dataset.name = "data:market";
        dataset.applied = 9;
        dataset.floors = 1;
        dataset.journalEntries = 12;
        dataset.cellRows = 5;
        dataset.appliedVector = { { 1, 9 }, { 2, 3 } };
        dataset.floorVector = { { 1, 4 } };
        metrics.datasets.push_back(std::move(dataset));
        return metrics;
    }
}

TEST(SyncDiagnosticsTest, TextContainsMetricFields) {
    auto text = LOICollection::data::sync::renderDiagnosticsText(sync_diagnostics_test::sampleMetrics());
    EXPECT_NE(text.find("applyRows=42"), std::string::npos);
    EXPECT_NE(text.find("applySkipped=5"), std::string::npos);
    EXPECT_NE(text.find("lastApplyLagMs=137"), std::string::npos);
    EXPECT_NE(text.find("lwwOverwrites=3"), std::string::npos);
    EXPECT_NE(text.find("snapshotBytesSent=4096"), std::string::npos);
    EXPECT_NE(text.find("snapshotBytesReceived=8192"), std::string::npos);
    EXPECT_NE(text.find("repairThrottled=7"), std::string::npos);
    EXPECT_EQ(text.rfind("DatabaseSync diagnostics: ", 0), 0u);
}

TEST(SyncDiagnosticsTest, TextContainsDatasetVectors) {
    auto text = LOICollection::data::sync::renderDiagnosticsText(sync_diagnostics_test::sampleMetrics());
    EXPECT_NE(text.find("dataset data:market: applied=9 floors=1 journalEntries=12 cellRows=5"), std::string::npos);
    EXPECT_NE(text.find("vector=[1:9,2:3]"), std::string::npos);
    EXPECT_NE(text.find("floors=[1:4]"), std::string::npos);
}

TEST(SyncDiagnosticsTest, JsonContainsMetricFields) {
    auto json = LOICollection::data::sync::renderDiagnosticsJson(sync_diagnostics_test::sampleMetrics());
    EXPECT_EQ(json.rfind("{\"applyRows\":42", 0), 0u);
    EXPECT_NE(json.find("\"applySkipped\":5"), std::string::npos);
    EXPECT_NE(json.find("\"lastApplyLagMs\":137"), std::string::npos);
    EXPECT_NE(json.find("\"lwwOverwrites\":3"), std::string::npos);
    EXPECT_NE(json.find("\"snapshotBytesSent\":4096"), std::string::npos);
    EXPECT_NE(json.find("\"snapshotBytesReceived\":8192"), std::string::npos);
    EXPECT_NE(json.find("\"repairThrottled\":7"), std::string::npos);
    EXPECT_EQ(json.back(), '}');
}

TEST(SyncDiagnosticsTest, JsonContainsDatasetVectors) {
    auto json = LOICollection::data::sync::renderDiagnosticsJson(sync_diagnostics_test::sampleMetrics());
    EXPECT_NE(json.find("\"name\":\"data:market\""), std::string::npos);
    EXPECT_NE(json.find("\"applied\":9"), std::string::npos);
    EXPECT_NE(json.find("\"appliedVector\":[{\"origin\":1,\"seq\":9},{\"origin\":2,\"seq\":3}]"), std::string::npos);
    EXPECT_NE(json.find("\"floorVector\":[{\"origin\":1,\"floorSeq\":4}]"), std::string::npos);
}

TEST(SyncDiagnosticsTest, JsonEscapesDatasetNames) {
    auto metrics = sync_diagnostics_test::sampleMetrics();
    metrics.datasets[0].name = "data:\"x\"\\y\nz";
    metrics.datasets[0].appliedVector.clear();
    metrics.datasets[0].floorVector.clear();
    auto json = LOICollection::data::sync::renderDiagnosticsJson(metrics);
    EXPECT_NE(json.find(R"("name":"data:\"x\"\\y\nz")"), std::string::npos);
    EXPECT_EQ(json.find('\n'), std::string::npos);
}

TEST(SyncDiagnosticsTest, JsonEmptyDatasetsStaysValid) {
    LOICollection::data::sync::SyncMetrics metrics;
    auto json = LOICollection::data::sync::renderDiagnosticsJson(metrics);
    EXPECT_NE(json.find("\"datasets\":[]"), std::string::npos);
    EXPECT_EQ(json.find("dataset "), std::string::npos);
}

TEST(SyncDiagnosticsTest, JsonParsesAndPreservesEscapedDatasetNames) {
    auto metrics = sync_diagnostics_test::sampleMetrics();
    metrics.datasets[0].name = "data:\"x\"\\y\nz";
    auto parsed = nlohmann::json::parse(
        LOICollection::data::sync::renderDiagnosticsJson(metrics)
    );
    EXPECT_EQ(parsed["applyRows"].get<std::uint64_t>(), 42u);
    EXPECT_EQ(parsed["lwwOverwrites"].get<std::uint64_t>(), 3u);
    EXPECT_EQ(parsed["repairThrottled"].get<std::uint64_t>(), 7u);
    EXPECT_EQ(parsed["datasets"][0]["name"].get<std::string>(), "data:\"x\"\\y\nz");
    EXPECT_EQ(parsed["datasets"][0]["appliedVector"][1]["origin"].get<std::uint64_t>(), 2u);
    EXPECT_EQ(parsed["datasets"][0]["floorVector"][0]["floorSeq"].get<std::uint64_t>(), 4u);
}

TEST(SyncDiagnosticsTest, TextOmitsEmptyVectors) {
    LOICollection::data::sync::SyncMetrics metrics;
    LOICollection::data::sync::DatasetMetrics dataset;
    dataset.name = "data:chat";
    dataset.applied = 4;
    metrics.datasets.push_back(dataset);
    auto text = LOICollection::data::sync::renderDiagnosticsText(metrics);
    EXPECT_NE(text.find("dataset data:chat: applied=4"), std::string::npos);
    EXPECT_EQ(text.find("vector=["), std::string::npos);
    EXPECT_EQ(text.find("floors=["), std::string::npos);
}
