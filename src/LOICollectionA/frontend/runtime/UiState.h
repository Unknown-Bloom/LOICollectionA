#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include "LOICollectionA/frontend/AST.h"

namespace LOICollection::frontend {
    class UiState {
    public:
        [[nodiscard]] ObjectRef adopt(std::string_view key, ObjectRef candidate);
        [[nodiscard]] ObjectRef adoptVariable(std::string_view variable, ObjectRef candidate);

        [[nodiscard]] std::size_t size() const noexcept { return this->mCells.size(); }

    private:
        [[nodiscard]] static bool isObservable(const ObjectRef& object);

        std::unordered_map<std::string, ObjectRef> mCells;
    };

    [[nodiscard]] UiState* activeUiState() noexcept;
}
