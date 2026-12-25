#pragma once

#include <string>

#include <ll/api/ui/base/Observable.h>

#include "LOICollectionA/frontend/stdlib/ObservableHandle.h"

namespace ObservableUIRawMessageClass {
    using ObservableUIRawMessageHandle = LOICollection::frontend::ObservableHandleT<ll::ui::ObservableUIRawMessage>;

    void registerClasses(const std::string& name);
}
