#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <utility>

#include "SandboxFiber.h"

#if defined(_WIN32)
    #include <windows.h>
#else
    #include <ucontext.h>
    #include <sys/mman.h>
#endif

namespace loic::test {
    struct SandboxFiberAccess {
        static void run(SandboxFiber& fiber) {
            fiber.run();
        }
    };

#if defined(_WIN32)
    namespace {
        thread_local void* gSchedulerFiber = nullptr;

        VOID WINAPI sandboxFiberTrampoline(LPVOID parameter) {
            auto* fiber = static_cast<SandboxFiber*>(parameter);
            SandboxFiberAccess::run(*fiber);
        }
    }

    SandboxFiber::SandboxFiber(std::size_t stackSize) : mStackSize(stackSize) {}

    void SandboxFiber::start(Entry entry) {
        this->mEntry = std::move(entry);
        if (!gSchedulerFiber)
            gSchedulerFiber = ConvertThreadToFiber(nullptr);
        this->mFiber = CreateFiberEx(this->mStackSize, this->mStackSize, 0, &sandboxFiberTrampoline, this);
        this->mStarted = true;
        this->mFinished = false;
    }

    SandboxFiber::~SandboxFiber() {
        if (this->mFiber) {
            DeleteFiber(this->mFiber);
            this->mFiber = nullptr;
        }
    }

    void SandboxFiber::resume() {
        if (this->mFiber && !this->mFinished)
            SwitchToFiber(this->mFiber);
    }

    void SandboxFiber::yield() {
        if (gSchedulerFiber)
            SwitchToFiber(gSchedulerFiber);
    }

    void SandboxFiber::exit() {
        this->mFinished = true;
        if (gSchedulerFiber)
            SwitchToFiber(gSchedulerFiber);
    }

    void SandboxFiber::run() {
        try {
            if (this->mEntry)
                this->mEntry();
        } catch (...) {
        }
        this->mFinished = true;
        if (gSchedulerFiber)
            SwitchToFiber(gSchedulerFiber);
    }
#else
    struct SandboxFiber::Context {
        ucontext_t fiber;
        ucontext_t caller;
    };

    namespace {
        void sandboxFiberTrampoline(std::uint32_t low, std::uint32_t high) {
            auto address = (static_cast<std::uintptr_t>(high) << 32) | static_cast<std::uintptr_t>(low);
            auto* fiber = reinterpret_cast<SandboxFiber*>(address);
            SandboxFiberAccess::run(*fiber);
        }
    }

    SandboxFiber::SandboxFiber(std::size_t stackSize) : mStackSize(stackSize) {}

    SandboxFiber::~SandboxFiber() {
        if (this->mStack)
            std::free(this->mStack);
        delete this->mContext;
    }

    void SandboxFiber::start(Entry entry) {
        this->mEntry = std::move(entry);
        if (!this->mStack)
            this->mStack = std::aligned_alloc(16, this->mStackSize);
        if (!this->mContext)
            this->mContext = new Context();
        std::memset(this->mContext, 0, sizeof(Context));
        getcontext(&this->mContext->fiber);
        this->mContext->fiber.uc_stack.ss_sp = this->mStack;
        this->mContext->fiber.uc_stack.ss_size = this->mStackSize;
        this->mContext->fiber.uc_link = nullptr;
        auto address = reinterpret_cast<std::uintptr_t>(this);
        auto low = static_cast<std::uint32_t>(address & 0xffffffffu);
        auto high = static_cast<std::uint32_t>(address >> 32);
        makecontext(
            &this->mContext->fiber,
            reinterpret_cast<void (*)()>(&sandboxFiberTrampoline),
            2,
            low,
            high
        );
        this->mStarted = true;
        this->mFinished = false;
    }

    void SandboxFiber::resume() {
        if (this->mStarted && !this->mFinished && this->mContext)
            swapcontext(&this->mContext->caller, &this->mContext->fiber);
    }

    void SandboxFiber::yield() {
        if (this->mContext)
            swapcontext(&this->mContext->fiber, &this->mContext->caller);
    }

    void SandboxFiber::exit() {
        this->mFinished = true;
        if (this->mContext)
            swapcontext(&this->mContext->fiber, &this->mContext->caller);
    }

    void SandboxFiber::run() {
        try {
            if (this->mEntry)
                this->mEntry();
        } catch (...) {
        }
        this->mFinished = true;
        if (this->mContext)
            swapcontext(&this->mContext->fiber, &this->mContext->caller);
    }
#endif
}
