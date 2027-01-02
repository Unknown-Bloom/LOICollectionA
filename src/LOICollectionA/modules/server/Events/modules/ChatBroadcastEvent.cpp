#include <memory>
#include <string>

#include <ll/api/event/Emitter.h>
#include <ll/api/event/EmitterBase.h>

#include "LOICollectionA/include/server/Events/modules/ChatBroadcastEvent.h"

namespace LOICollection::server::Events {
    std::string ChatBroadcastEvent::getUuid() const {
        return mUuid;
    }

    std::string ChatBroadcastEvent::getName() const {
        return mName;
    }

    std::string ChatBroadcastEvent::getContent() const {
        return mContent;
    }

    long long ChatBroadcastEvent::getTime() const {
        return mTime;
    }

    std::string ChatBroadcastEvent::getSource() const {
        return mSource;
    }

    static std::unique_ptr<ll::event::EmitterBase> ChatBroadcastEmitterFactory();
    class ChatBroadcastEventEmitter : public ll::event::Emitter<ChatBroadcastEmitterFactory, ChatBroadcastEvent> {};

    static std::unique_ptr<ll::event::EmitterBase> ChatBroadcastEmitterFactory() {
        return std::make_unique<ChatBroadcastEventEmitter>();
    }
}
