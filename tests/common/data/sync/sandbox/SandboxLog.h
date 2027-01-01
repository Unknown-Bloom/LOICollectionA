#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "LOICollectionA/data/sync/SyncLog.h"
#include "SandboxScheduler.h"

namespace loic::test {
    struct LogEntry {
        NodeId nodeId = 0;
        LOICollection::data::sync::LogLevel level = LOICollection::data::sync::LogLevel::Info;
        std::string message;
    };

    class SandboxLog {
    public:
        void append(NodeId nodeId, LOICollection::data::sync::LogLevel level, std::string_view message);
        void clear();

        [[nodiscard]] std::vector<LogEntry> const& entries() const noexcept;
        [[nodiscard]] std::vector<LogEntry> entries(NodeId nodeId) const;
        [[nodiscard]] std::size_t count(NodeId nodeId) const;

    private:
        std::vector<LogEntry> mEntries;
    };

    class SandboxLogSink final : public LOICollection::data::sync::ISyncLogSink {
    public:
        SandboxLogSink(SandboxLog& log, NodeId nodeId);

        void log(LOICollection::data::sync::LogLevel level, std::string_view message) override;

    private:
        SandboxLog* mLog = nullptr;
        NodeId mNodeId = 0;
    };
}
