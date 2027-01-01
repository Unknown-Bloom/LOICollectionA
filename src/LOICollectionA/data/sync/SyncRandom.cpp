#include <sodium.h>

#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncRandom.h"

namespace LOICollection::data::sync {
    void RealSyncRandom::fillBytes(std::uint8_t* out, std::size_t size) {
        SyncCrypto::ensureInitialized();
        if (out && size > 0)
            randombytes_buf(out, size);
    }

    std::uint64_t RealSyncRandom::nextU64() {
        std::uint64_t value = 0;
        this->fillBytes(reinterpret_cast<std::uint8_t*>(&value), sizeof(value));
        return value;
    }
}
