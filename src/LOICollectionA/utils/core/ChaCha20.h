#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::utils {
    class ChaCha20 {
    public:
        LOICOLLECTION_A_NDAPI static std::string crypt(
            std::string_view key, std::string_view nonce, std::uint32_t counter, std::string_view data
        );

        LOICOLLECTION_A_NDAPI static std::string keystream(
            std::string_view key, std::string_view nonce, std::uint32_t counter, std::size_t size
        );
    };
}
