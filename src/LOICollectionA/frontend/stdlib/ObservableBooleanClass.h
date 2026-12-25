#pragma once

#include <string>

#include <ll/api/ui/base/Observable.h>

#include "LOICollectionA/frontend/stdlib/ObservableHandle.h"

namespace ObservableBooleanClass {
    using ObservableBooleanHandle = LOICollection::frontend::ObservableHandleT<ll::ui::ObservableBoolean>;

    void registerClasses(const std::string& name);
}
