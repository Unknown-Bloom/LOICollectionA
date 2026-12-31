#pragma once

#include <string>
#include <mutex>
#include <utility>
#include <unordered_map>

#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>

namespace LOICollection::modules {
    class EventListeners {
    public:
        EventListeners() = default;
        EventListeners(EventListeners const&) = delete;
        EventListeners& operator=(EventListeners const&) = delete;

        template <typename Event, typename Callback>
        void add(std::string name, Callback&& callback) {
            auto listener = ll::event::EventBus::getInstance().emplaceListener<Event>(std::forward<Callback>(callback));

            this->replace(std::move(name), std::move(listener));
        }

        template <typename Event, typename Callback>
        void add(std::string name, Callback&& callback, ll::event::EventPriority priority) {
            auto listener = ll::event::EventBus::getInstance().emplaceListener<Event>(std::forward<Callback>(callback), priority);

            this->replace(std::move(name), std::move(listener));
        }

        bool remove(std::string const& name) {
            ll::event::ListenerPtr listener;
            {
                std::lock_guard lock(this->mMutex);

                auto it = this->mListeners.find(name);
                if (it == this->mListeners.end())
                    return false;

                listener = std::move(it->second);
                this->mListeners.erase(it);
            }

            if (listener)
                ll::event::EventBus::getInstance().removeListener(listener);

            return true;
        }

        void clear() {
            std::unordered_map<std::string, ll::event::ListenerPtr> listeners;
            {
                std::lock_guard lock(this->mMutex);

                listeners.swap(this->mListeners);
            }

            for (auto& [_, listener] : listeners) {
                if (listener)
                    ll::event::EventBus::getInstance().removeListener(listener);
            }
        }

    private:
        void replace(std::string name, ll::event::ListenerPtr listener) {
            ll::event::ListenerPtr previous;
            {
                std::lock_guard lock(this->mMutex);

                if (auto it = this->mListeners.find(name); it != this->mListeners.end()) {
                    previous = std::move(it->second);
                    it->second = std::move(listener);
                } else {
                    this->mListeners.emplace(std::move(name), std::move(listener));
                }
            }

            if (previous)
                ll::event::EventBus::getInstance().removeListener(previous);
        }

        std::unordered_map<std::string, ll::event::ListenerPtr> mListeners;
        mutable std::mutex mMutex;
    };
}
