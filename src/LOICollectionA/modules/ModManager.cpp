#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <shared_mutex>
#include <algorithm>

#include "LOICollectionA/include/ModuleBase.h"
#include "LOICollectionA/include/ModulePriority.h"

#include "LOICollectionA/include/ModManager.h"

namespace LOICollection::modules {
    struct Module {
        std::string name;

        ModulePriority priority { ModulePriority::Normal };

        std::shared_ptr<ModuleBase> registry;
    };

    struct ModManager::Impl {
        mutable std::shared_mutex mMutex;
        std::vector<Module> mRegistries;
    };

    ModManager::ModManager() : mImpl(std::make_unique<Impl>()) {}
    ModManager::~ModManager() = default;

    ModManager& ModManager::getInstance() {
        static ModManager instance;
        return instance;
    }

    void ModManager::registry(std::shared_ptr<ModuleBase> modules, const std::string& name, ModulePriority priority) {
        std::unique_lock lock(this->mImpl->mMutex);

        auto position = std::upper_bound(
            this->mImpl->mRegistries.begin(),
            this->mImpl->mRegistries.end(),
            priority,
            [](ModulePriority value, const Module& module) -> bool {
                return value < module.priority;
            }
        );

        this->mImpl->mRegistries.insert(position, Module{ name, priority, std::move(modules) });
    }

    void ModManager::unregistry(const std::string& name) {
        std::unique_lock lock(this->mImpl->mMutex);

        auto it = std::find_if(this->mImpl->mRegistries.begin(), this->mImpl->mRegistries.end(), [&name](const Module& a) -> bool {
            return a.name == name;
        });

        if (it != this->mImpl->mRegistries.end())
            this->mImpl->mRegistries.erase(it);
    }

    std::shared_ptr<ModuleBase> ModManager::getModule(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);

        auto it = std::find_if(this->mImpl->mRegistries.begin(), this->mImpl->mRegistries.end(), [&name](const Module& a) -> bool {
            return a.name == name;
        });

        return it == this->mImpl->mRegistries.end() ? nullptr : it->registry;
    }

    std::vector<std::string> ModManager::mods() const {
        std::shared_lock lock(this->mImpl->mMutex);

        std::vector<std::string> mods;
        mods.reserve(this->mImpl->mRegistries.size());

        for (const auto& it : this->mImpl->mRegistries)
            mods.push_back(it.name);

        return mods;
    }
}
