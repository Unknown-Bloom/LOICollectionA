#pragma once

#include <cstddef>
#include <functional>

namespace loic::test {
    struct SandboxFiberAccess;

    class SandboxFiber {
    public:
        using Entry = std::function<void()>;

        explicit SandboxFiber(std::size_t stackSize = 128 * 1024);
        ~SandboxFiber();

        SandboxFiber(SandboxFiber const&) = delete;
        SandboxFiber& operator=(SandboxFiber const&) = delete;

        void start(Entry entry);
        void resume();
        void yield();
        void exit();

    private:
        friend struct SandboxFiberAccess;
        void run();

        Entry mEntry;
        std::size_t mStackSize = 0;
        bool mStarted = false;
        bool mFinished = false;
#if defined(_WIN32)
        void* mFiber = nullptr;
#else
        void* mStack = nullptr;
        struct Context;
        Context* mContext = nullptr;
#endif
    };
}
