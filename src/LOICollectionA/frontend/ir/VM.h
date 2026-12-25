#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <functional>
#include <unordered_map>
#include <chrono>

#include "LOICollectionA/base/Macro.h"

#include "LOICollectionA/frontend/Callback.h"
#include "LOICollectionA/frontend/CancelToken.h"
#include "LOICollectionA/frontend/Context.h"
#include "LOICollectionA/frontend/DiagnosticEngine.h"
#include "LOICollectionA/frontend/ir/ChunkCache.h"
#include "LOICollectionA/frontend/ir/CycleCollector.h"
#include "LOICollectionA/frontend/ir/Lir.h"
#include "LOICollectionA/frontend/sandbox/SandboxBudget.h"
#include "LOICollectionA/frontend/sandbox/SandboxReport.h"

namespace LOICollection::frontend::ir {
    class VM;
}

namespace LOICollection::frontend::ir::detail {
    extern thread_local VM* tlsCurrentVM;
}

namespace LOICollection::frontend::ir {
    class VM {
    public:
        LOICOLLECTION_A_NDAPI VM(DiagnosticEngine& diag) : VM(diag, std::make_shared<GlobalsTable>()) {}

        LOICOLLECTION_A_NDAPI VM(DiagnosticEngine& diag, std::shared_ptr<GlobalsTable> globalsTable)
            : diagnostics(diag),
              globals(std::move(globalsTable)) {}

        LOICOLLECTION_A_NDAPI ValueNode::ValueType run(
            const std::shared_ptr<const Chunk>& chunk,
            const Context& ctx
        );

        enum class RunOutcome { Completed, Yielded, SliceExpired, Blocked, Failed, Canceled };
        enum class BlockKind { None, Sleep, Recv, Join };

        struct TaskEvent {
            BlockKind kind = BlockKind::None;
            ValueNode::ValueType arg;
            uint64_t joinTarget = 0;
            std::chrono::steady_clock::time_point wakeupAt;
        };

        LOICOLLECTION_A_NDAPI RunOutcome runTask(
            const FunctionRefPtr& func,
            const CallbackTypeValues& args,
            size_t sliceInstructions,
            const CallbackTypePlaces& placeholders = {}
        );

        LOICOLLECTION_A_API   void setSchedulerManaged(bool managed) { mSchedulerManaged = managed; }
        LOICOLLECTION_A_NDAPI bool isSchedulerManaged() const { return mSchedulerManaged; }

        LOICOLLECTION_A_API   void requestYield() { if (mSchedulerManaged) mStopRequest = StopKind::Yield; }
        LOICOLLECTION_A_API   void requestSleep(std::chrono::steady_clock::time_point at) { if (mSchedulerManaged) { mStopRequest = StopKind::Sleep; mWakeupAt = at; } }
        LOICOLLECTION_A_API   void requestRecv() { if (mSchedulerManaged) mStopRequest = StopKind::Recv; }
        LOICOLLECTION_A_API   void requestJoin(uint64_t target) { if (mSchedulerManaged) { mStopRequest = StopKind::Join; mJoinTarget = target; } }
        LOICOLLECTION_A_API   void requestCancel() { if (mSchedulerManaged) mStopRequest = StopKind::Cancel; }

        LOICOLLECTION_A_API   void setCancelToken(CancelToken token) { mCancelToken = std::move(token); }
        LOICOLLECTION_A_NDAPI const CancelToken& cancelToken() const { return mCancelToken; }

        LOICOLLECTION_A_NDAPI const TaskEvent& blockInfo() const { return mBlockInfo; }
        LOICOLLECTION_A_NDAPI const ValueNode::ValueType& taskResult() const { return mTaskResult; }

        LOICOLLECTION_A_API   static VM* current() { return detail::tlsCurrentVM; }

        LOICOLLECTION_A_API   void setBudget(const sandbox::SandboxBudget& budget) { *mBudget = budget; }
        LOICOLLECTION_A_NDAPI const sandbox::SandboxBudget& budget() const { return *mBudget; }
        LOICOLLECTION_A_API   sandbox::SandboxBudget& mutableBudget() { return *mBudget; }
        LOICOLLECTION_A_API   std::shared_ptr<sandbox::SandboxBudget> budgetHandle() const { return mBudget; }
        LOICOLLECTION_A_NDAPI const sandbox::SandboxReport& report() const { return mReport; }

        LOICOLLECTION_A_API void reportBudgetViolation(
            sandbox::SandboxBudget::Violation violation, const std::string& message
        );

        LOICOLLECTION_A_API void reset();

        LOICOLLECTION_A_API void setGlobals(std::shared_ptr<GlobalsTable> globalsTable) {
            globals = std::move(globalsTable);
        }

        LOICOLLECTION_A_API void setHeap(std::shared_ptr<CycleCollector> heap) {
            if (heap)
                this->mHeap = std::move(heap);
        }

        [[nodiscard]] LOICOLLECTION_A_NDAPI CycleCollector& heap() const { return *mHeap; }

        [[nodiscard]] UiState* uiState() const noexcept { return this->globals ? this->globals->uiState.get() : nullptr; }

        LOICOLLECTION_A_NDAPI DiagnosticEngine& diagnosticsEngine() { return diagnostics; }

        LOICOLLECTION_A_NDAPI static ValueNode::ValueType callFunctionRef(
            const FunctionRefPtr& func,
            const CallbackTypeValues& args,
            const CallbackTypePlaces& placeholders,
            DiagnosticEngine& diagnostics,
            const sandbox::SandboxBudget* budget = nullptr
        );

        LOICOLLECTION_A_NDAPI static std::string valueToString(const ValueNode::ValueType& val);
        LOICOLLECTION_A_NDAPI static std::string typeNameOf(const ValueNode::ValueType& val);
        LOICOLLECTION_A_NDAPI static ValueNode::ValueType applyArithmetic(const ValueNode::ValueType& left, const ValueNode::ValueType& right, Op op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});
        LOICOLLECTION_A_NDAPI static ValueNode::ValueType applyArithmetic(const ValueNode::ValueType& left, const ValueNode::ValueType& right, const std::string& op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});
        LOICOLLECTION_A_NDAPI static ValueNode::ValueType applyUnary(const ValueNode::ValueType& operand, Op op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});
        LOICOLLECTION_A_NDAPI static ValueNode::ValueType applyUnary(const ValueNode::ValueType& operand, const std::string& op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});
        LOICOLLECTION_A_NDAPI static bool valueToBool(const ValueNode::ValueType& val);
        LOICOLLECTION_A_NDAPI static bool applyComparison(const ValueNode::ValueType& left, const ValueNode::ValueType& right, Op op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});
        LOICOLLECTION_A_NDAPI static bool applyComparison(const ValueNode::ValueType& left, const ValueNode::ValueType& right, const std::string& op, DiagnosticEngine& diagnostics, const SourceLocation& loc = {});

    private:
        struct Frame {
            std::reference_wrapper<const Chunk> chunk;

            size_t ip = 0;
            size_t localsBase = 0;
            size_t localsSize = 0;

            ValueNode::ValueType thisObj;
            bool hasThis = false;

            ValueNode::ValueType pendingPush;
            bool hasPending = false;

            int returnReg = -1;
            bool topLevel = false;

            std::size_t budgetStringBytes = 0;

            explicit Frame(const Chunk& chunkRef)
                : chunk(chunkRef), localsSize(chunkRef.slotCount) {}
        };

        DiagnosticEngine& diagnostics;
        SourceLocation currentLoc;

        sandbox::SandboxReport mReport;
        std::shared_ptr<sandbox::SandboxBudget> mBudget = std::make_shared<sandbox::SandboxBudget>();

        std::vector<Frame> frames;
        std::vector<ValueNode::ValueType> localPool;

        ValueNode::ValueType deadReg;

        std::shared_ptr<GlobalsTable> globals;

        std::shared_ptr<ChunkCache> mCache = std::make_shared<ChunkCache>();
        const Chunk* mCacheChunk = nullptr;

        struct FieldCacheEntry {
            const Instr* instr = nullptr;
            const FieldLayout* layout = nullptr;
            int slot = -1;
        };

        struct ByNameCacheEntry {
            const Instr* instr = nullptr;
            int classIndex = -1;
            int ordinal = -1;
        };

        struct HostCallCacheEntry {
            const Instr* instr = nullptr;
            std::string namespaces;
            std::string function;
        };

        static constexpr std::size_t kInlineCacheSize = 128;
        static constexpr std::size_t kHostCallCacheSize = 32;

        std::array<FieldCacheEntry, kInlineCacheSize> mFieldCache{};
        std::array<ByNameCacheEntry, kInlineCacheSize> mByNameCache{};
        std::array<HostCallCacheEntry, kHostCallCacheSize> mHostCallCache{};
        std::uint64_t mInlineEpoch = 0;

        std::shared_ptr<CycleCollector> mHeap = std::make_shared<CycleCollector>();

        [[nodiscard]] const FieldLayoutPtr& classLayout(const Chunk& chunk, int classIndex);

        template <std::size_t Size>
        [[nodiscard]] static std::size_t inlineCacheSlot(const Instr* instr) {
            return (reinterpret_cast<std::uintptr_t>(instr) >> 4) & (Size - 1);
        }

        [[nodiscard]] int resolveFieldSlot(Object& obj, const std::string& name, const Instr& instr);

        ValueNode::ValueType execute(
            const std::shared_ptr<const Chunk>& owner,
            const CallbackTypePlaces& placeholders
        );

        template <bool Managed>
        ValueNode::ValueType executeLoop(
            const std::shared_ptr<const Chunk>& owner,
            const CallbackTypePlaces& placeholders
        );

        [[nodiscard]] ValueNode::ValueType& regOf(Frame& frame, int index);
        [[nodiscard]] const ValueNode::ValueType& regOf(const Frame& frame, int index);

        void setReg(Frame& frame, int index, ValueNode::ValueType value);

        [[nodiscard]] std::vector<ValueNode::ValueType> collectArgs(const Frame& frame, int base, int count);

        void placeArgs(std::size_t sourceBase, int count, std::size_t offset = 0);

        void releaseLocalStrings();

        void storeVariable(
            const Chunk& chunk,
            Frame& frame,
            const std::string& name,
            const ValueNode::ValueType& val
        );

        bool pushFrame(Frame&& frame);

        [[nodiscard]] bool isDerived(const Chunk& chunk, int derivedClassIndex, int baseClassIndex) const;

        [[nodiscard]] static ValueNode::ValueType cloneValue(const ValueNode::ValueType& val, std::size_t depth = 0);

        [[nodiscard]] bool accountValue(const ValueNode::ValueType& value);

        [[nodiscard]] bool adoptArray(ArrayValue& arr);

        void storeNativeResult(Frame& frame, int index, ValueNode::ValueType value);

        void setupRootFrame(const FunctionRefPtr& func, const CallbackTypeValues& args);

        enum class StopKind { None, Yield, Slice, Sleep, Recv, Join, Cancel };

        StopKind mStopRequest = StopKind::None;
        CancelToken mCancelToken;
        bool mSchedulerManaged = false;
        RunOutcome mOutcome = RunOutcome::Completed;
        TaskEvent mBlockInfo;
        ValueNode::ValueType mTaskResult;
        std::chrono::steady_clock::time_point mWakeupAt{};
        uint64_t mJoinTarget = 0;
        size_t mSliceRemaining = 0;

        struct ExecArgs {
            const std::shared_ptr<const Chunk>& owner;
            const Chunk& chunk;
            const Chunk& cur;
            Frame& frame;
            const Instr& instr;
            const CallbackTypePlaces& placeholders;
        };

        void failBudget(sandbox::SandboxBudget::Violation violation, const std::string& message);

        void execLoadConst(ExecArgs& s);
        void execMove(ExecArgs& s);
        void execOptional(ExecArgs& s);
        void execLocalSlot(ExecArgs& s);
        void execVariable(ExecArgs& s);
        void execFieldAccess(ExecArgs& s);
        void execArray(ExecArgs& s);
        void execClosure(ExecArgs& s);
        void execInstanceof(ExecArgs& s);
        void execEnum(ExecArgs& s);
        void execObjectCreate(ExecArgs& s);

        bool invokeClosureMethod(ExecArgs& s, const std::string& methodName, int argCount);

        void execMethodDispatch(ExecArgs& s);
        void execNativeCall(ExecArgs& s);
        void execFunctionCall(ExecArgs& s);
        void execArithmetic(ExecArgs& s);
        void execComparison(ExecArgs& s);
        void execLogic(ExecArgs& s);
        void execHostCall(ExecArgs& s);
        void execBranch(ExecArgs& s);
    };
}
