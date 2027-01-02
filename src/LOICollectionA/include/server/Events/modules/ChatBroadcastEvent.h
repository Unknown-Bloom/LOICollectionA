#pragma once

#include <string>
#include <utility>

#include <ll/api/event/Event.h>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::server::Events {
    class ChatBroadcastEvent final : public ll::event::Event {
    protected:
        std::string mUuid;
        std::string mName;
        std::string mContent;
        long long mTime;
        std::string mSource;

    public:
        explicit ChatBroadcastEvent(
            std::string uuid,
            std::string name,
            std::string content,
            long long time,
            std::string source
        ) : mUuid(std::move(uuid)),
            mName(std::move(name)),
            mContent(std::move(content)),
            mTime(time),
            mSource(std::move(source)) {}

        LOICOLLECTION_A_NDAPI std::string getUuid() const;
        LOICOLLECTION_A_NDAPI std::string getName() const;
        LOICOLLECTION_A_NDAPI std::string getContent() const;
        LOICOLLECTION_A_NDAPI long long getTime() const;
        LOICOLLECTION_A_NDAPI std::string getSource() const;
    };
}
