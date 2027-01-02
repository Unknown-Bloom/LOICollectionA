#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"

#include "LOICollectionA/include/ModuleBase.h"
#include "LOICollectionA/include/ModManager.h"

namespace ll::io {
    class Logger;
}

namespace Config {
    struct C_Web;
}

namespace LOICollection::server::Plugins {
    struct WebStoreSnapshot {
        std::string id;
        std::string name;
        std::string icon;
        std::string owner;
        std::string introduce;
    };

    enum class WebPluginErrorCode : int {
        Invalid = 1
    };

    struct WebPluginErrorCategory : std::error_category {
        [[nodiscard]] const char* name() const noexcept override {
            return "WebPluginError";
        }

        [[nodiscard]] std::string message(int ev) const override {
            switch (static_cast<WebPluginErrorCode>(ev)) {
                case WebPluginErrorCode::Invalid: return "Plugin is invalid";
                default:
                    return "Unknown";
            }
        }
    };

    class WebPlugin : public std::enable_shared_from_this<WebPlugin>,
                      public modules::ModuleBase,
                      public modules::AutoRegister<WebPlugin> {
    public:
        ~WebPlugin();

        WebPlugin(WebPlugin const&) = delete;
        WebPlugin(WebPlugin&&) = delete;
        WebPlugin& operator=(WebPlugin const&) = delete;
        WebPlugin& operator=(WebPlugin&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI static std::shared_ptr<WebPlugin> getShared();
        LOICOLLECTION_A_NDAPI static std::error_code makeErrorCode(WebPluginErrorCode e);

        LOICOLLECTION_A_NDAPI std::shared_ptr<ll::io::Logger> getLogger();

        LOICOLLECTION_A_NDAPI const Config::C_Web& getOptions() const;

        LOICOLLECTION_A_NDAPI bool isValid();

        LOICOLLECTION_A_NDAPI long long getNodeId() const;

        LOICOLLECTION_A_NDAPI long long getUptimeSeconds() const;

    public:
        LOICOLLECTION_A_NDAPI bool isPlayerOnline(const std::string& uuid) const;

        LOICOLLECTION_A_NDAPI int getOnlineCount() const;

        LOICOLLECTION_A_NDAPI std::vector<std::string> getOnlineNames() const;

        LOICOLLECTION_A_NDAPI std::vector<std::pair<std::string, long long>> getWealthRankingSnapshot() const;

        LOICOLLECTION_A_NDAPI std::vector<WebStoreSnapshot> getStoreRankingSnapshot() const;

        LOICOLLECTION_A_API void refreshSnapshots();

    public:
        LOICOLLECTION_A_NDAPI std::string getName() override;

        LOICOLLECTION_A_NDAPI modules::ModulePriority getPriority() override;

        LOICOLLECTION_A_API ll::Expected<bool> load() override;
        LOICOLLECTION_A_API ll::Expected<bool> unload() override;
        LOICOLLECTION_A_API ll::Expected<bool> registry() override;
        LOICOLLECTION_A_API ll::Expected<bool> unregistry() override;

    private:
        WebPlugin();

        struct RevokeOperation;

        void registeryCommand();
        void listenEvent();
        void unlistenEvent();
        void refreshPresence();
        void refreshRankings();
        void broadcastPresence();
        std::string buildPresenceJson() const;

        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
