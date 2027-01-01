#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>

#include "LOICollectionA/data/sync/SyncLog.h"

namespace LOICollection::data::sync {
    void RealSyncLogSink::log(LogLevel level, std::string_view message) {
        auto logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        switch (level) {
            case LogLevel::Info:
                logger->info("{}", message);
                break;
            case LogLevel::Warn:
                logger->warn("{}", message);
                break;
            case LogLevel::Error:
                logger->error("{}", message);
                break;
        }
    }
}
