#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "LOICollectionA/data/sync/SyncTypes.h"

namespace loic::test {
    using NodeId = LOICollection::data::sync::NodeId;

    struct SandboxEventRecord {
        std::int64_t timeMs = 0;
        NodeId nodeId = 0;
        std::string type;
        std::string key;
    };

    struct ScheduledEvent {
        std::int64_t timeMs = 0;
        std::uint64_t sequence = 0;
        std::function<void()> fn;
        bool cancelled = false;
    };

    class SandboxScheduler {
    public:
        explicit SandboxScheduler(bool strict = true);
        ~SandboxScheduler();

        SandboxScheduler(SandboxScheduler const&) = delete;
        SandboxScheduler& operator=(SandboxScheduler const&) = delete;

        [[nodiscard]] std::int64_t nowMs() const noexcept;
        [[nodiscard]] std::int64_t wallMs() const noexcept;
        [[nodiscard]] bool strict() const noexcept;
        void requireTask(char const* api) const;
        [[nodiscard]] bool hasCurrentTask() const noexcept;
        [[nodiscard]] NodeId currentTaskNode() const noexcept;

        std::shared_ptr<ScheduledEvent> scheduleEvent(std::int64_t timeMs, std::function<void()> fn);
        void spawn(NodeId nodeId, std::function<void()> fn);
        void runInline(NodeId nodeId, std::function<void()> fn);
        void runFor(std::int64_t ms);
        void blockUntil(std::int64_t deadlineMs);
        void wakeAllSleepers();
        void yieldCurrent();

        void recordEvent(NodeId nodeId, std::string_view type, std::string_view key = {});
        [[nodiscard]] std::vector<SandboxEventRecord> const& events() const noexcept;

    private:
        struct Task;

        struct ReadyCompare {
            bool operator()(std::shared_ptr<Task> const& a, std::shared_ptr<Task> const& b) const;
        };

        struct EventCompare {
            bool operator()(
                std::shared_ptr<ScheduledEvent> const& a,
                std::shared_ptr<ScheduledEvent> const& b
            ) const;
        };

        std::shared_ptr<Task> createTask(NodeId nodeId, std::function<void()> fn);
        void enqueueReady(std::shared_ptr<Task> task);
        void runTaskBody(Task* task);

        std::priority_queue<std::shared_ptr<Task>, std::vector<std::shared_ptr<Task>>, ReadyCompare> mReady;
        std::priority_queue<
            std::shared_ptr<ScheduledEvent>,
            std::vector<std::shared_ptr<ScheduledEvent>>,
            EventCompare
        > mEvents;
        std::unordered_map<std::uint64_t, std::shared_ptr<Task>> mTasks;
        std::vector<std::weak_ptr<Task>> mSleepers;
        std::vector<SandboxEventRecord> mEventLog;
        std::uint64_t mNextTaskId = 1;
        std::uint64_t mWakeSequence = 0;
        std::uint64_t mEventSequence = 0;
        std::uint64_t mSleepToken = 0;
        std::int64_t mNowMs = 0;
        std::int64_t mWallBaseMs = 1700000000000;
        bool mStrict = true;

        static thread_local Task* sCurrent;
    };
}
