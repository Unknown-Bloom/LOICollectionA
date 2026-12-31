#pragma once

#include <string>
#include <string_view>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::utils {
    class Hmac {
    public:
        LOICOLLECTION_A_NDAPI static std::string sha256(std::string_view key, std::string_view data);
        LOICOLLECTION_A_NDAPI static bool constantTimeEquals(std::string_view left, std::string_view right) noexcept;
    };
}
