#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "LOICollectionA/frontend/Callback.h"
#include "LOICollectionA/frontend/runtime/UiState.h"

namespace LOICollection::frontend {
    struct ObservableHandle : NativeHandle {
        std::optional<std::string> persistenceKey;
    };

    template <class Observable>
    struct ObservableHandleT : ObservableHandle {
        using SubscriptionId = typename Observable::SubscriptionId;

        std::unique_ptr<Observable> base;
        std::vector<SubscriptionId> subscriptions;

        void release() override {
            if (this->base)
                for (SubscriptionId id : this->subscriptions)
                    this->base->unsubscribe(id);

            this->subscriptions.clear();
        }

        ~ObservableHandleT() override { this->release(); }
    };

    inline ObjectRef finalizeObservable(
        std::string_view className,
        std::shared_ptr<ObservableHandle> handle,
        const CallbackTypeValues& args
    ) {
        auto object = std::make_shared<Object>();
        object->className = className;
        object->classIndex = -1;
        object->native = handle;

        if (args.size() < 3)
            return object;

        const auto& key = std::get<std::string>(args[2]);
        handle->persistenceKey = key;

        if (key.empty())
            return object;

        if (UiState* state = activeUiState())
            return state->adopt(key, std::move(object));

        return object;
    }
}
