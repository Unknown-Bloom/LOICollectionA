#include "LOICollectionA/include/DatabaseSyncDriver.h"

namespace LOICollection {
    DatabaseSyncDriver& DatabaseSyncDriver::getInstance() {
        static DatabaseSyncDriver instance;
        return instance;
    }
}
