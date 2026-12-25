#pragma once

#include <string>

#include <ll/api/ui/base/Observable.h>

#include "LOICollectionA/frontend/stdlib/ObservableHandle.h"

namespace ObservableStringClass {
    using ObservableStringHandle = LOICollection::frontend::ObservableHandleT<ll::ui::ObservableString>;

    void registerClasses(const std::string& name);
}
