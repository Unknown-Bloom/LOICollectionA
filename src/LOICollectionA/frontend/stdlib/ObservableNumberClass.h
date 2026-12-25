#pragma once

#include <string>

#include <ll/api/ui/base/Observable.h>

#include "LOICollectionA/frontend/stdlib/ObservableHandle.h"

namespace ObservableNumberClass {
    using ObservableNumberHandle = LOICollection::frontend::ObservableHandleT<ll::ui::ObservableNumber>;

    void registerClasses(const std::string& name);
}
