#include <algorithm>
#include <utility>

#include "SandboxLog.h"

namespace loic::test {
    void SandboxLog::append(
        NodeId nodeId, LOICollection::data::sync::LogLevel level, std::string_view message
    ) {
        this->mEntries.push_back(LogEntry{ nodeId, level, std::string(message) });
    }

    void SandboxLog::clear() {
        this->mEntries.clear();
    }

    std::vector<LogEntry> const& SandboxLog::entries() const noexcept {
        return this->mEntries;
    }

    std::vector<LogEntry> SandboxLog::entries(NodeId nodeId) const {
        std::vector<LogEntry> out;
        for (auto const& entry : this->mEntries)
            if (entry.nodeId == nodeId)
                out.push_back(entry);
        return out;
    }

    std::size_t SandboxLog::count(NodeId nodeId) const {
        return static_cast<std::size_t>(std::count_if(
            this->mEntries.begin(), this->mEntries.end(),
            [nodeId](LogEntry const& entry) -> bool { return entry.nodeId == nodeId; }
        ));
    }

    SandboxLogSink::SandboxLogSink(SandboxLog& log, NodeId nodeId)
        : mLog(&log), mNodeId(nodeId) {}

    void SandboxLogSink::log(
        LOICollection::data::sync::LogLevel level, std::string_view message
    ) {
        if (this->mLog)
            this->mLog->append(this->mNodeId, level, message);
    }
}
