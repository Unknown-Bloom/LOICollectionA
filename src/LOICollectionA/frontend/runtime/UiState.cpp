#include "LOICollectionA/frontend/runtime/UiState.h"

#include <string_view>

#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/stdlib/ObservableHandle.h"

namespace LOICollection::frontend {
    namespace {
        constexpr std::string_view kObservableClasses[]{
            "ObservableString",
            "ObservableNumber",
            "ObservableBoolean",
            "ObservableUIRawMessage",
        };
    }

    GlobalsTable::GlobalsTable()
        : uiState(std::make_shared<UiState>()) {}

    GlobalsTable::~GlobalsTable() {
        if (this->budgetOwner)
            this->budgetOwner->releaseBytes(this->budgetStringBytes);
    }

    bool UiState::isObservable(const ObjectRef& object) {
        if (!object || !object->native)
            return false;

        for (const std::string_view name : kObservableClasses)
            if (object->className == name)
                return true;

        return false;
    }

    ObjectRef UiState::adopt(std::string_view key, ObjectRef candidate) {
        std::string name(key);
        const auto existing = this->mCells.find(name);
        if (existing != this->mCells.end() && existing->second->className == candidate->className)
            return existing->second;

        this->mCells.insert_or_assign(std::move(name), candidate);
        return candidate;
    }

    ObjectRef UiState::adoptVariable(std::string_view variable, ObjectRef candidate) {
        if (!isObservable(candidate))
            return candidate;

        const auto* handle = static_cast<ObservableHandle*>(candidate->native.get());
        if (handle->persistenceKey.has_value())
            return candidate;

        return this->adopt(variable, std::move(candidate));
    }

    UiState* activeUiState() noexcept {
        if (auto* vm = ir::VM::current())
            return vm->uiState();

        return nullptr;
    }
}
