#pragma once

#include <functional>
#include <memory>
#include <string_view>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::data::sync {
    enum class LogLevel {
        Info,
        Warn,
        Error
    };

    class ISyncLogSink {
    public:
        virtual ~ISyncLogSink() = default;

        virtual void log(LogLevel level, std::string_view message) = 0;
    };

    class RealSyncLogSink final : public ISyncLogSink {
    public:
        LOICOLLECTION_A_API void log(LogLevel level, std::string_view message) override;
    };
}
