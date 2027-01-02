#pragma once

#include <any>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "LOICollectionA/base/Macro.h"

namespace oatpp::async {
    class Action;
}

namespace LOICollection::server::Plugins {
    struct WebDispatchOutcome {
        bool ok = false;
        int status = 500;
        std::string code = "internal_error";
        std::string message = "Internal error";
        std::string body;
        std::any payload;
    };

    class WebDispatchSlot;

    class WebDispatch {
    public:
        explicit WebDispatch(int timeoutMs, std::size_t maxPending = 256);

        ~WebDispatch();

        WebDispatch(WebDispatch const&) = delete;
        WebDispatch(WebDispatch&&) = delete;
        WebDispatch& operator=(WebDispatch const&) = delete;
        WebDispatch& operator=(WebDispatch&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI std::shared_ptr<WebDispatchSlot> submit(std::function<WebDispatchOutcome()> task);

        LOICOLLECTION_A_NDAPI static bool done(const std::shared_ptr<WebDispatchSlot>& slot);

        LOICOLLECTION_A_NDAPI static WebDispatchOutcome take(const std::shared_ptr<WebDispatchSlot>& slot);

        LOICOLLECTION_A_NDAPI static oatpp::async::Action waitAsync(const std::shared_ptr<WebDispatchSlot>& slot);

        LOICOLLECTION_A_API void stop();

        LOICOLLECTION_A_NDAPI std::size_t pending() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
