#pragma once

#include <memory>
#include <string>
#include <functional>

#include "ll/api/coro/Executor.h"

#include "LOICollectionA/base/Macro.h"

class TimerManager : public std::enable_shared_from_this<TimerManager> {
public:
    LOICOLLECTION_A_API   explicit TimerManager(ll::coro::NonNullExecutorRef executor);
    LOICOLLECTION_A_API   ~TimerManager();

    LOICOLLECTION_A_API   void schedule(std::string id, ll::coro::Duration delay, std::function<void()> callback);
    LOICOLLECTION_A_API   void loopSchedule(std::string id, ll::coro::Duration delay, std::function<void()> callback);

    LOICOLLECTION_A_API   bool cancel(const std::string& id);
    LOICOLLECTION_A_API   void cancelAndWait(const std::string& id);
    LOICOLLECTION_A_API   void cancelAndWaitAll();
    LOICOLLECTION_A_NDAPI bool has(const std::string& id) const;

    LOICOLLECTION_A_API   void cancelAll();
    LOICOLLECTION_A_API   void remove(const std::string& id);

    LOICOLLECTION_A_API   void setExecutor(ll::coro::NonNullExecutorRef executor);

    LOICOLLECTION_A_NDAPI ll::coro::NonNullExecutorRef getExecutor() const;

private:
    struct State;

    void startTimer(std::string id, ll::coro::Duration delay, std::function<void()> callback, bool repeat);

    std::shared_ptr<State> mState;
};
