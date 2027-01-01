#pragma push_macro("MessageBox")
#undef MessageBox

#include <memory>
#include <string>
#include <fstream>
#include <optional>
#include <filesystem>
#include <functional>
#include <unordered_map>
#include <shared_mutex>
#include <mutex>
#include <utility>
#include <cstdint>
#include <type_traits>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/player/PlayerDisconnectEvent.h>
#include <ll/api/ui/form/CustomForm.h>
#include <ll/api/ui/form/MessageBox.h>

#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/frontend/AST.h"
#include "LOICollectionA/frontend/Lexer.h"
#include "LOICollectionA/frontend/Parser.h"
#include "LOICollectionA/frontend/DiagnosticEngine.h"
#include "LOICollectionA/frontend/ScriptLoader.h"
#include "LOICollectionA/frontend/SemanticAnalyzer.h"

#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/ir/Compiler.h"
#include "LOICollectionA/frontend/ir/Optimizer.h"
#include "LOICollectionA/frontend/ir/ChunkSerializer.h"
#include "LOICollectionA/frontend/ir/Abi.h"

#include "LOICollectionA/utils/core/Sha256.h"

#include "LOICollectionA/frontend/builtin/ui/form/CustomFormClass.h"
#include "LOICollectionA/frontend/builtin/ui/form/MessageBoxClass.h"
#include "LOICollectionA/frontend/builtin/ui/form/PaginatedFormClass.h"
#include "LOICollectionA/frontend/builtin/ui/form/ScriptFormClass.h"

#include "LOICollectionA/include/form/GUIManager.h"
#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/frontend/sandbox/ScriptPermission.h"

#include "LOICollectionA/frontend/ir/ChunkCache.h"
#include "LOICollectionA/frontend/runtime/ScriptHeap.h"
#include "LOICollectionA/frontend/runtime/ScriptVMRegistry.h"
#include "LOICollectionA/frontend/runtime/Scheduler.h"

namespace LOICollection::form::detail {
    constexpr std::uintmax_t kMaxScriptFileBytes = 64 << 20;

    void warnIfMissingPermission(const std::string& id) {
        const auto permission = ServiceProvider::getInstance().getService<LOICollection::frontend::sandbox::ScriptPermissionService>();
        if (permission && !permission->gate().hasEntry(id))
            ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                ->warn("script '{}' loaded without a permission entry — all capabilities denied", id);
    }

    template <typename Registry>
    auto eraseForm(Registry& registry, const std::string& uuid, const std::string& id) {
        using HandleRef = typename Registry::mapped_type::mapped_type;
        std::pair<bool, HandleRef> result{ false, nullptr };
        auto owner = registry.find(uuid);
        if (owner == registry.end())
            return result;

        result.first = true;
        if (auto handle = owner->second.find(id); handle != owner->second.end()) {
            result.second = std::move(handle->second);
            owner->second.erase(handle);
        }

        if (owner->second.empty())
            registry.erase(owner);

        return result;
    }

    template <typename Registry>
    auto drainHandles(Registry& registry) {
        using HandleRef = typename Registry::mapped_type::mapped_type;
        std::vector<HandleRef> handles;
        for (auto& [_, byOwner] : registry)
            for (auto& [__, handle] : byOwner)
                if (handle)
                    handles.push_back(std::move(handle));

        registry.clear();
        return handles;
    }

    template <typename Registry>
    auto drainOwner(Registry& registry, const std::string& uuid) {
        using HandleRef = typename Registry::mapped_type::mapped_type;
        std::vector<HandleRef> handles;
        if (auto owner = registry.find(uuid); owner != registry.end()) {
            for (auto& [_, handle] : owner->second)
                if (handle)
                    handles.push_back(std::move(handle));

            registry.erase(owner);
        }

        return handles;
    }

    template <typename Registry>
    auto detachScriptViews(Registry& registry, const std::string& scriptId) {
        using HandleRef = typename Registry::mapped_type::mapped_type;
        std::vector<HandleRef> closing;
        for (auto owner = registry.begin(); owner != registry.end();) {
            auto& handles = owner->second;
            for (auto handle = handles.begin(); handle != handles.end();) {
                if (handle->second->scriptId != scriptId) {
                    ++handle;
                    continue;
                }

                closing.push_back(std::move(handle->second));
                handle = handles.erase(handle);
            }

            if (handles.empty())
                owner = registry.erase(owner);
            else
                ++owner;
        }

        return closing;
    }

    template <typename Handle>
    bool ownedByOtherScript(const std::shared_ptr<Handle>& existing, const std::shared_ptr<Handle>& incoming) {
        return existing && !existing->scriptId.empty() && !incoming->scriptId.empty()
            && existing->scriptId != incoming->scriptId;
    }

    template <typename Handle>
    bool handleShowing(const std::shared_ptr<Handle>& handle) {
        if constexpr (requires { handle->base->isShowing(); })
            if (handle->base && handle->base->isShowing())
                return true;

        if constexpr (requires { handle->box->isShowing(); })
            if (handle->box && handle->box->isShowing())
                return true;

        return false;
    }

    template <typename Registry>
    bool isShowingIn(const Registry& registry, const std::string& uuid, const std::string& formId, const std::string& scriptId) {
        const auto owner = registry.find(uuid);
        if (owner == registry.end())
            return false;

        const auto handle = owner->second.find(formId);
        return handle != owner->second.end() && handle->second->scriptId == scriptId && handleShowing(handle->second);
    }

    template <typename Handle>
    void closeHandle(const std::shared_ptr<Handle>& handle) {
        if constexpr (requires { handle->base->close(); }) {
            if (handle->base && handle->base->isShowing()) {
                [[maybe_unused]] auto result = handle->base->close();
            }
        }

        if constexpr (requires { handle->box->close(); }) {
            if (handle->box && handle->box->isShowing()) {
                [[maybe_unused]] auto result = handle->box->close();
            }
        }
    }
}

namespace LOICollection::form {
    using namespace detail;

    struct GUIManager::Impl {
        mutable std::shared_mutex mMutex;
        std::mutex mLoadMutex;
        ll::event::ListenerPtr mPlayerDisconnectListener;

        std::unordered_map<std::string, std::shared_ptr<frontend::ir::Chunk>> cache;
        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<frontend::GlobalsTable>>> globals;

        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<CustomFormClass::CustomFormHandle>>> forms;
        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<MessageBoxClass::MessageBoxHandle>>> boxs;
        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>>> paginatedForms;
        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<ScriptFormClass::ScriptFormHandle>>> scriptForms;

        std::unordered_map<std::string, ValueCallback> values;
        std::unordered_map<std::string, RequestCallback> requests;
        std::unordered_map<std::string, Callback> callbacks;

        void loadChunk(const std::string& scriptId, const std::shared_ptr<frontend::ir::Chunk>& chunk) {
            std::shared_ptr<frontend::ir::Chunk> oldChunk;
            std::vector<std::shared_ptr<CustomFormClass::CustomFormHandle>> closingForms;
            std::vector<std::shared_ptr<MessageBoxClass::MessageBoxHandle>> closingBoxs;
            std::vector<std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>> closingPaginatedForms;
            std::vector<std::shared_ptr<ScriptFormClass::ScriptFormHandle>> closingScriptForms;

            {
                std::unique_lock lock(this->mMutex);
                if (auto it = this->cache.find(scriptId); it != this->cache.end()) {
                    oldChunk = std::move(it->second);
                    it->second = chunk;
                } else {
                    this->cache.emplace(scriptId, chunk);
                }

                closingForms = detachScriptViews(this->forms, scriptId);
                closingBoxs = detachScriptViews(this->boxs, scriptId);
                closingPaginatedForms = detachScriptViews(this->paginatedForms, scriptId);
                closingScriptForms = detachScriptViews(this->scriptForms, scriptId);
            }

            if (oldChunk)
                frontend::ir::ChunkCacheRegistry::getInstance().release(oldChunk.get());

            for (const auto& handle : closingForms)
                closeHandle(handle);

            for (const auto& handle : closingBoxs)
                closeHandle(handle);

            for (const auto& handle : closingPaginatedForms)
                closeHandle(handle);

            for (const auto& handle : closingScriptForms)
                closeHandle(handle);

            frontend::runtime::ProcScheduler::getInstance().cancelScript(scriptId);
            frontend::runtime::ScriptVMRegistry::getInstance().releaseScript(scriptId);
            frontend::runtime::ScriptHeapRegistry::getInstance().release(scriptId);
            warnIfMissingPermission(scriptId);
        }
    };

    GUIManager::GUIManager() : mImpl(std::make_unique<Impl>()) {}
    GUIManager::~GUIManager() = default;

    std::shared_ptr<frontend::GlobalsTable> GUIManager::scriptGlobals(const std::string& id, Player& player) {
        const std::string uuid = player.getUuid().asString();

        std::unique_lock lock(this->mImpl->mMutex);
        auto& byPlayer = this->mImpl->globals[id];
        if (auto it = byPlayer.find(uuid); it != byPlayer.end())
            return it->second;

        return byPlayer.emplace(uuid, std::make_shared<frontend::GlobalsTable>()).first->second;
    }

    void GUIManager::releasePlayerGlobals(Player& player) {
        const std::string uuid = player.getUuid().asString();

        {
            std::unique_lock lock(this->mImpl->mMutex);
            for (auto& [_, byPlayer] : this->mImpl->globals)
                byPlayer.erase(uuid);
        }

        frontend::runtime::ProcScheduler::getInstance().cancelOwner(uuid);
        frontend::runtime::ScriptVMRegistry::getInstance().releaseOwner(uuid);
    }

    GUIManager& GUIManager::getInstance() {
        static GUIManager instance;
        return instance;
    }

    void GUIManager::start() {
        if (this->mImpl->mPlayerDisconnectListener)
            return;

        this->mImpl->mPlayerDisconnectListener = ll::event::EventBus::getInstance()
            .emplaceListener<ll::event::PlayerDisconnectEvent>([](ll::event::PlayerDisconnectEvent& event) -> void {
                GUIManager::getInstance().releasePlayerUI(event.self());
            });
    }

    void GUIManager::stop() {
        if (this->mImpl->mPlayerDisconnectListener) {
            ll::event::EventBus::getInstance().removeListener(this->mImpl->mPlayerDisconnectListener);
            this->mImpl->mPlayerDisconnectListener.reset();
        }

        this->releaseAllUI();
    }

    ll::Expected<std::string> GUIManager::readFile(const std::string& path) {
        std::error_code ec;
        auto size = std::filesystem::file_size(path, ec);
        if (ec)
            return ll::makeErrorCodeError(ec);
        if (size > kMaxScriptFileBytes)
            return ll::makeStringError("Script file exceeds the 64 MiB limit: " + path);

        std::ifstream file(path, std::ios::binary);
        if (!file)
            return ll::makeErrorCodeError(std::make_error_code(std::errc::no_such_file_or_directory));

        std::string content(size, '\0');
        if (!file.read(content.data(), static_cast<std::streamsize>(size)))
            return ll::makeErrorCodeError(std::make_error_code(std::errc::io_error));

        return content;
    }

    ll::Expected<void> GUIManager::writeFile(const std::string& path, const std::string& content) {
        std::ofstream file(path, std::ios::binary);
        if (!file)
            return ll::makeErrorCodeError(std::make_error_code(std::errc::io_error));

        if (!file.write(content.data(), static_cast<std::streamsize>(content.size())))
            return ll::makeErrorCodeError(std::make_error_code(std::errc::io_error));

        return {};
    }

    ll::Expected<void> GUIManager::load(const std::string& id, const std::string& path) {
        std::lock_guard loadLock(this->mImpl->mLoadMutex);
        frontend::DiagnosticEngine diagnostics;

        using Serializer = frontend::ir::ChunkSerializer;

        Serializer::Header header;
        header.scriptId = id;
        header.abiFingerprint = frontend::ir::abiFingerprint();

        std::shared_ptr<frontend::ir::Chunk> compiled;
        bool hasSource = false;

        if (auto content = this->readFile(path); content.has_value()) {
            const std::string rootDir = std::filesystem::path(path).parent_path().string();
            auto result = frontend::ScriptLoader::load(
                path, rootDir,
                [this](const std::string& file) -> std::optional<std::string> {
                    auto data = this->readFile(file);
                    if (!data.has_value())
                        return std::nullopt;

                    return data.value();
                },
                diagnostics
            );
            if (!result)
                return ll::makeStringError(diagnostics.getErrorMessage());

            frontend::SemanticAnalyzer analyzer(diagnostics);
            analyzer.analyze(*result->program);

            if (diagnostics.hasErrors())
                return ll::makeStringError(diagnostics.getErrorMessage());

            if (diagnostics.hasWarnings())
                return ll::makeStringError(diagnostics.getWarningMessage());

            frontend::ir::Compiler mCompiler(diagnostics);
            compiled = std::make_shared<frontend::ir::Chunk>(mCompiler.compile(*result->program));
            if (diagnostics.hasErrors())
                return ll::makeStringError(diagnostics.getErrorMessage());

            header.sourceHash = result->hashes.back();
            header.importHashes.assign(result->hashes.begin(), result->hashes.end() - 1);
            hasSource = true;
        }

        const std::string packagePath = path + ".lcp";

        if (auto blob = this->readFile(packagePath); blob.has_value()) {
            std::string bodyChecksum;

            if (auto chunk = Serializer::deserialize(blob.value(), header, &bodyChecksum)) {
                if (auto debug = this->readFile(packagePath + ".dbg"); debug.has_value())
                    if (!Serializer::attachDebugInfo(*chunk, debug.value(), bodyChecksum))
                        ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                            ->warn("script '{}' has a stale debug package — loaded without debug info", id);

                this->mImpl->loadChunk(id, std::make_shared<frontend::ir::Chunk>(std::move(*chunk)));
                return {};
            }
        }

        if (!hasSource)
            return ll::makeStringError(
                "load: Script '" + id + "' has no readable source and no valid bytecode package");

        frontend::ir::Optimizer optimizer;
        optimizer.optimize(*compiled);

        if (diagnostics.hasErrors())
            return ll::makeStringError(diagnostics.getErrorMessage());

        std::string bodyChecksum;
        auto blob = Serializer::serialize(*compiled, header, &bodyChecksum);
        if (blob) {
            this->writeFile(packagePath, *blob);
            if (auto debug = Serializer::serializeDebugInfo(*compiled, bodyChecksum))
                this->writeFile(packagePath + ".dbg", *debug);
        }

        this->mImpl->loadChunk(id, compiled);

        return {};
    }

    ll::Expected<void> GUIManager::execute(const std::string& id) {
        std::shared_ptr<frontend::ir::Chunk> cached;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            if (auto it = this->mImpl->cache.find(id); it != this->mImpl->cache.end())
                cached = it->second;
        }

        if (!cached)
            return ll::makeStringError("execute: No corresponding bytecode cache was found");

        frontend::Context context;
        context.scriptId = id;
        context.params = frontend::Context::withScriptId(std::move(context.params), id);

        return this->runFormScript(cached, context, id, std::make_shared<frontend::GlobalsTable>());
    }

    ll::Expected<void> GUIManager::runFormScript(
        const std::shared_ptr<const frontend::ir::Chunk>& cached,
        const frontend::Context& context,
        const std::string& id,
        std::shared_ptr<frontend::GlobalsTable> globals
    ) {
        const auto budget = frontend::sandbox::budgetForScript(id);
        auto pooled = frontend::runtime::ScriptVMRegistry::getInstance().tryGetOrCreate(id, context.ownerId);

        if (!frontend::runtime::ScriptVMSession::holds(pooled.get())) {
            frontend::runtime::ScriptVMSession session(*pooled, std::move(globals), budget);
            [[maybe_unused]] auto sessionResult = session.vm().run(cached, context);
            if (session.diagnostics().hasErrors())
                return ll::makeStringError(session.diagnostics().getErrorMessage());
            return {};
        }

        frontend::DiagnosticEngine diagnostics;
        frontend::ir::VM vm(diagnostics, std::move(globals));
        vm.setHeap(frontend::runtime::ScriptHeapRegistry::getInstance().forScript(id));
        vm.setBudget(budget);
        [[maybe_unused]] auto vmResult = vm.run(cached, context);
        if (diagnostics.hasErrors())
            return ll::makeStringError(diagnostics.getErrorMessage());
        return {};
    }

    ll::Expected<void> GUIManager::open(const std::string& id, const std::string& formId, Player& player, const frontend::ArrayRef& ctx) {
        const std::string ownerId = player.getUuid().asString();
        std::shared_ptr<frontend::ir::Chunk> cached;

        {
            std::shared_lock lock(this->mImpl->mMutex);
            if (auto it = this->mImpl->cache.find(id); it != this->mImpl->cache.end())
                cached = it->second;

            if (cached && (isShowingIn(this->mImpl->forms, ownerId, formId, id)
                || isShowingIn(this->mImpl->boxs, ownerId, formId, id)
                || isShowingIn(this->mImpl->paginatedForms, ownerId, formId, id)
                || isShowingIn(this->mImpl->scriptForms, ownerId, formId, id)))
                return {};
        }

        if (!cached)
            return ll::makeStringError("open: No corresponding bytecode cache was found");

        auto mCtx = ctx ? ctx : std::make_shared<frontend::ArrayValue>();
        frontend::Context context{ std::ref(player), mCtx };
        context.scriptId = id;
        context.ownerId = ownerId;
        context.params = frontend::Context::withOwnerId(std::move(context.params), ownerId);

        if (auto err = this->runFormScript(cached, context, id, this->scriptGlobals(id, player)); !err.has_value())
            return err;

        GUIManagerType type = static_cast<GUIManagerType>(0);
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto contains = [&](const auto& registry) {
                auto owner = registry.find(ownerId);
                return owner != registry.end() && owner->second.contains(formId);
            };

            if (contains(this->mImpl->forms))
                type = GUIManagerType::CustomForm;
            else if (contains(this->mImpl->boxs))
                type = GUIManagerType::MessageBox;
            else if (contains(this->mImpl->paginatedForms))
                type = GUIManagerType::PaginatedForm;
            else if (contains(this->mImpl->scriptForms))
                type = GUIManagerType::ScriptForm;
        }

        switch (type) {
            case GUIManagerType::CustomForm: return this->switchToCustomForm(formId, player, id);
            case GUIManagerType::MessageBox: return this->switchToMessageBox(formId, player, id);
            case GUIManagerType::PaginatedForm: return this->switchToPaginatedForm(formId, player, id);
            case GUIManagerType::ScriptForm: return this->switchToScriptForm(formId, player, id);
            default: return ll::makeStringError("open: Fuzzy matching can't find the specific form type");
        }
    }

    ll::Expected<void> GUIManager::open(
        const std::string& id, const std::string& formId, GUIManagerType type, Player& player, const frontend::ArrayRef& ctx
    ) {
        const std::string ownerId = player.getUuid().asString();
        std::shared_ptr<frontend::ir::Chunk> cached;

        {
            std::shared_lock lock(this->mImpl->mMutex);
            if (auto it = this->mImpl->cache.find(id); it != this->mImpl->cache.end())
                cached = it->second;

            if (cached) {
                bool showing = false;
                switch (type) {
                    case GUIManagerType::CustomForm: showing = isShowingIn(this->mImpl->forms, ownerId, formId, id); break;
                    case GUIManagerType::MessageBox: showing = isShowingIn(this->mImpl->boxs, ownerId, formId, id); break;
                    case GUIManagerType::PaginatedForm: showing = isShowingIn(this->mImpl->paginatedForms, ownerId, formId, id); break;
                    case GUIManagerType::ScriptForm: showing = isShowingIn(this->mImpl->scriptForms, ownerId, formId, id); break;
                    default: break;
                }

                if (showing)
                    return {};
            }
        }

        if (!cached)
            return ll::makeStringError("open: No corresponding bytecode cache was found");

        auto mCtx = ctx ? ctx : std::make_shared<frontend::ArrayValue>();
        frontend::Context context{ std::ref(player), mCtx };
        context.scriptId = id;
        context.ownerId = ownerId;
        context.params = frontend::Context::withOwnerId(std::move(context.params), ownerId);

        if (auto err = this->runFormScript(cached, context, id, this->scriptGlobals(id, player)); !err.has_value())
            return err;

        switch (type) {
            case GUIManagerType::CustomForm: return this->switchToCustomForm(formId, player, id);
            case GUIManagerType::MessageBox: return this->switchToMessageBox(formId, player, id);
            case GUIManagerType::PaginatedForm: return this->switchToPaginatedForm(formId, player, id);
            case GUIManagerType::ScriptForm: return this->switchToScriptForm(formId, player, id);
            default: break;
        }

        return ll::makeStringError("open: Fuzzy matching can't find the specific form type");
    }

    ll::Expected<void> GUIManager::switchToCustomForm(const std::string& id, Player& player, const std::string& scriptId) {
        auto handle = this->getCustomFormUI(id, player);
        if (!handle.has_value())
            return ll::Unexpected(handle.error());

        if (!scriptId.empty() && !handle.value()->scriptId.empty() && handle.value()->scriptId != scriptId)
            return ll::makeStringError("CustomForm '" + id + "' belongs to another script");

        if (!handle.value()->show) {
            auto result = handle.value()->base->show([this, id, handle = handle.value(), player = std::ref(player)](ll::ui::ScreenSession::Result) mutable -> void {
                if (auto current = this->getCustomFormUI(id, player.get());
                    current.has_value() && current.value() == handle)
                    this->unregisterCustomFormUI(id, player.get());
            });
            if (!result)
                return ll::Unexpected(result.error());

            return {};
        }

        const auto budget = frontend::sandbox::budgetForScript(handle.value()->scriptId);

        auto result = handle.value()->base->show([this, id, handle = handle.value(), player = std::ref(player), budget](ll::ui::ScreenSession::Result closeResult) mutable -> void {
            frontend::DiagnosticEngine diagnostics;
            frontend::CallbackTypeValues values;

            if (closeResult.has_value())
                values.emplace_back(static_cast<int>(*closeResult));
            else
                values.emplace_back(std::monostate{});

            [[maybe_unused]] auto cbResult = frontend::ir::VM::callFunctionRef(
                handle->show, values,
                frontend::Context::withOwnerId(
                    frontend::Context::withScriptId(frontend::Context{ player }.params, handle->scriptId),
                    player.get().getUuid().asString()
                ),
                diagnostics, &budget
            );

            if (diagnostics.hasErrors()) {
                ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                    ->error("CustomForm::show callback: {}", diagnostics.getErrorMessage());
            }

            if (auto current = this->getCustomFormUI(id, player.get());
                current.has_value() && current.value() == handle)
                this->unregisterCustomFormUI(id, player.get());
        });

        if (!result)
            return ll::Unexpected(result.error());

        return {};
    }

    ll::Expected<void> GUIManager::switchToMessageBox(const std::string& id, Player& player, const std::string& scriptId) {
        auto handle = this->getMessageBoxUI(id, player);
        if (!handle.has_value())
            return ll::Unexpected(handle.error());

        if (!scriptId.empty() && !handle.value()->scriptId.empty() && handle.value()->scriptId != scriptId)
            return ll::makeStringError("MessageBox '" + id + "' belongs to another script");

        if (!handle.value()->show) {
            auto result = handle.value()->base->show([this, id, handle = handle.value(), player = std::ref(player)](ll::ui::MessageBox::Result) mutable -> void{
                if (auto current = this->getMessageBoxUI(id, player.get());
                    current.has_value() && current.value() == handle)
                    this->unregisterMessageBoxUI(id, player.get());
            });
            if (!result)
                return ll::Unexpected(result.error());

            return {};
        }

        const auto budget = frontend::sandbox::budgetForScript(handle.value()->scriptId);

        auto result = handle.value()->base->show([this, id, handle = handle.value(), player = std::ref(player), budget](ll::ui::MessageBox::Result closeResult) mutable -> void {
            frontend::DiagnosticEngine diagnostics;
            frontend::CallbackTypeValues values;

            if (closeResult.has_value()) {
                auto resultObj = std::make_shared<frontend::Object>();
                resultObj->className = "MessageBoxResult";
                resultObj->classIndex = -1;
                resultObj->assign("closeReason", static_cast<int>(closeResult->closeReason));
                resultObj->assign("selection", closeResult->selection
                    ? frontend::TypedValue(static_cast<int>(*closeResult->selection))
                    : frontend::TypedValue(std::monostate{}));

                values.emplace_back(resultObj);
            } else {
                values.emplace_back(std::monostate{});
            }

            [[maybe_unused]] auto cbResult = frontend::ir::VM::callFunctionRef(
                handle->show, values,
                frontend::Context::withOwnerId(
                    frontend::Context::withScriptId(frontend::Context{ player }.params, handle->scriptId),
                    player.get().getUuid().asString()
                ),
                diagnostics, &budget
            );

            if (diagnostics.hasErrors()) {
                ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                    ->error("MessageBox::show callback: {}", diagnostics.getErrorMessage());
            }

            if (auto current = this->getMessageBoxUI(id, player.get());
                current.has_value() && current.value() == handle)
                this->unregisterMessageBoxUI(id, player.get());
        });

        if (!result)
            return ll::Unexpected(result.error());

        return {};
    }

    ll::Expected<void> GUIManager::switchToPaginatedForm(const std::string& id, Player& player, const std::string& scriptId) {
        auto handle = this->getPaginatedFormUI(id, player);
        if (!handle.has_value())
            return ll::Unexpected(handle.error());

        if (!scriptId.empty() && !handle.value()->scriptId.empty() && handle.value()->scriptId != scriptId)
            return ll::makeStringError("PaginatedForm '" + id + "' belongs to another script");

        if (!handle.value()->base)
            return ll::makeStringError("PaginatedForm is not built");

        const auto budget = frontend::sandbox::budgetForScript(handle.value()->scriptId);

        auto result = handle.value()->base->show([this, id, handle = handle.value(), player = std::ref(player), budget](ll::ui::ScreenSession::Result closeResult) mutable -> void {
            auto resultObj = std::make_shared<frontend::Object>();
            resultObj->className = "PaginatedFormResult";
            resultObj->classIndex = -1;

            if (closeResult.has_value())
                resultObj->assign("closeReason", static_cast<int>(*closeResult));
            else
                resultObj->assign("closeReason", std::monostate{});

            resultObj->assign("selection", handle->selection);
            resultObj->assign("selectionIndex", handle->selectionIndex);
            resultObj->assign("page", handle->selectionPage);

            if (handle->show) {
                frontend::DiagnosticEngine diagnostics;
                frontend::CallbackTypeValues values{ resultObj };

                [[maybe_unused]] auto cbResult = frontend::ir::VM::callFunctionRef(
                    handle->show, values,
                    frontend::Context::withOwnerId(
                        frontend::Context::withScriptId(frontend::Context{ player }.params, handle->scriptId),
                        player.get().getUuid().asString()
                    ),
                    diagnostics, &budget
                );

                if (diagnostics.hasErrors()) {
                    ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                        ->error("PaginatedForm::show callback: {}", diagnostics.getErrorMessage());
                }
            }

            if (auto current = this->getPaginatedFormUI(id, player.get());
                current.has_value() && current.value() == handle)
                this->unregisterPaginatedFormUI(id, player.get());
        });

        if (!result)
            return ll::Unexpected(result.error());

        return {};
    }

    ll::Expected<void> GUIManager::switchToScriptForm(const std::string& id, Player& player, const std::string& scriptId) {
        auto handle = this->getScriptFormUI(id, player);
        if (!handle.has_value())
            return ll::Unexpected(handle.error());

        if (!scriptId.empty() && !handle.value()->scriptId.empty() && handle.value()->scriptId != scriptId)
            return ll::makeStringError("ScriptForm '" + id + "' belongs to another script");

        const auto budget = frontend::sandbox::budgetForScript(handle.value()->scriptId);

        auto finish = [this, id, handle = handle.value(), player = std::ref(player), budget]() mutable -> void {
            if (handle->pendingSubflow) {
                if (handle->onClosed)
                    handle->onClosed(player.get());

                if (auto current = this->getScriptFormUI(id, player.get());
                    current.has_value() && current.value() == handle)
                    this->unregisterScriptFormUI(id, player.get());
                return;
            }

            if (handle->onClosed)
                handle->onClosed(player.get());

            if (handle->show) {
                frontend::DiagnosticEngine diagnostics;
                frontend::CallbackTypeValues values;

                auto resultObj = handle->makeResult ? handle->makeResult() : nullptr;
                values.emplace_back(resultObj ? frontend::TypedValue(resultObj) : frontend::TypedValue{});

                [[maybe_unused]] auto cbResult = frontend::ir::VM::callFunctionRef(
                    handle->show, values,
                    frontend::Context::withOwnerId(
                        frontend::Context::withScriptId(frontend::Context{ player }.params, handle->scriptId),
                        player.get().getUuid().asString()
                    ),
                    diagnostics, &budget
                );

                if (diagnostics.hasErrors()) {
                    ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA")
                        ->error("ScriptForm::show callback: {}", diagnostics.getErrorMessage());
                }
            }

            if (auto current = this->getScriptFormUI(id, player.get());
                current.has_value() && current.value() == handle)
                this->unregisterScriptFormUI(id, player.get());
        };

        if (handle.value()->base) {
            auto result = handle.value()->base->show([finish](ll::ui::ScreenSession::Result) mutable -> void {
                finish();
            });
            if (!result)
                return ll::Unexpected(result.error());

            return {};
        }

        if (handle.value()->box) {
            auto result = handle.value()->box->show([finish, handle = handle.value()](ll::ui::MessageBox::Result closeResult) mutable -> void {
                if (handle->onBoxResult)
                    handle->onBoxResult(closeResult);

                finish();
            });
            if (!result)
                return ll::Unexpected(result.error());

            return {};
        }

        return ll::makeStringError("ScriptForm is not built");
    }

    void GUIManager::registerCustomFormUI(const std::string& id, std::shared_ptr<CustomFormClass::CustomFormHandle> form, Player& player) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& byPlayer = this->mImpl->forms[player.getUuid().asString()];
        if (auto it = byPlayer.find(id); it != byPlayer.end() && detail::ownedByOtherScript(it->second, form))
            return;

        byPlayer.insert_or_assign(id, std::move(form));
    }

    void GUIManager::registerMessageBoxUI(const std::string& id, std::shared_ptr<MessageBoxClass::MessageBoxHandle> box, Player& player) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& byPlayer = this->mImpl->boxs[player.getUuid().asString()];
        if (auto it = byPlayer.find(id); it != byPlayer.end() && detail::ownedByOtherScript(it->second, box))
            return;

        byPlayer.insert_or_assign(id, std::move(box));
    }

    void GUIManager::registerPaginatedFormUI(const std::string& id, std::shared_ptr<PaginatedFormClass::PaginatedFormHandle> form, Player& player) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& byPlayer = this->mImpl->paginatedForms[player.getUuid().asString()];
        if (auto it = byPlayer.find(id); it != byPlayer.end() && detail::ownedByOtherScript(it->second, form))
            return;

        byPlayer.insert_or_assign(id, std::move(form));
    }

    void GUIManager::registerScriptFormUI(const std::string& id, std::shared_ptr<ScriptFormClass::ScriptFormHandle> form, Player& player) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& byPlayer = this->mImpl->scriptForms[player.getUuid().asString()];
        if (auto it = byPlayer.find(id); it != byPlayer.end() && detail::ownedByOtherScript(it->second, form))
            return;

        byPlayer.insert_or_assign(id, std::move(form));
    }

    bool GUIManager::unregisterCustomFormUI(const std::string& id, Player& player) {
        std::pair<bool, std::shared_ptr<CustomFormClass::CustomFormHandle>> removed;
        {
            std::unique_lock lock(this->mImpl->mMutex);
            removed = eraseForm(this->mImpl->forms, player.getUuid().asString(), id);
        }

        if (removed.second)
            removed.second->release();

        return removed.first;
    }

    bool GUIManager::unregisterPaginatedFormUI(const std::string& id, Player& player) {
        std::pair<bool, std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>> removed;
        {
            std::unique_lock lock(this->mImpl->mMutex);
            removed = eraseForm(this->mImpl->paginatedForms, player.getUuid().asString(), id);
        }

        if (removed.second)
            removed.second->release();

        return removed.first;
    }

    bool GUIManager::unregisterMessageBoxUI(const std::string& id, Player& player) {
        std::pair<bool, std::shared_ptr<MessageBoxClass::MessageBoxHandle>> removed;
        {
            std::unique_lock lock(this->mImpl->mMutex);
            removed = eraseForm(this->mImpl->boxs, player.getUuid().asString(), id);
        }

        if (removed.second)
            removed.second->release();

        return removed.first;
    }

    bool GUIManager::unregisterScriptFormUI(const std::string& id, Player& player) {
        std::pair<bool, std::shared_ptr<ScriptFormClass::ScriptFormHandle>> removed;
        {
            std::unique_lock lock(this->mImpl->mMutex);
            removed = eraseForm(this->mImpl->scriptForms, player.getUuid().asString(), id);
        }

        if (removed.second)
            removed.second->release();

        return removed.first;
    }

    void GUIManager::releasePlayerUI(Player& player) {
        const std::string uuid = player.getUuid().asString();
        std::vector<std::shared_ptr<CustomFormClass::CustomFormHandle>> forms;
        std::vector<std::shared_ptr<MessageBoxClass::MessageBoxHandle>> boxs;
        std::vector<std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>> paginatedForms;
        std::vector<std::shared_ptr<ScriptFormClass::ScriptFormHandle>> scriptForms;

        {
            std::unique_lock lock(this->mImpl->mMutex);
            forms = drainOwner(this->mImpl->forms, uuid);
            boxs = drainOwner(this->mImpl->boxs, uuid);
            paginatedForms = drainOwner(this->mImpl->paginatedForms, uuid);
            scriptForms = drainOwner(this->mImpl->scriptForms, uuid);
        }

        for (const auto& handle : forms)
            handle->release();

        for (const auto& handle : boxs)
            handle->release();

        for (const auto& handle : paginatedForms)
            handle->release();

        for (const auto& handle : scriptForms)
            handle->release();

        this->releasePlayerGlobals(player);
    }

    void GUIManager::releaseAllUI() {
        std::vector<std::shared_ptr<CustomFormClass::CustomFormHandle>> forms;
        std::vector<std::shared_ptr<MessageBoxClass::MessageBoxHandle>> boxs;
        std::vector<std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>> paginatedForms;
        std::vector<std::shared_ptr<ScriptFormClass::ScriptFormHandle>> scriptForms;
        std::vector<std::shared_ptr<frontend::ir::Chunk>> chunks;

        {
            std::unique_lock lock(this->mImpl->mMutex);
            forms = drainHandles(this->mImpl->forms);
            boxs = drainHandles(this->mImpl->boxs);
            paginatedForms = drainHandles(this->mImpl->paginatedForms);
            scriptForms = drainHandles(this->mImpl->scriptForms);

            chunks.reserve(this->mImpl->cache.size());
            for (auto& [_, chunk] : this->mImpl->cache)
                if (chunk)
                    chunks.push_back(std::move(chunk));

            this->mImpl->cache.clear();
            this->mImpl->globals.clear();
        }

        for (const auto& handle : forms)
            handle->release();

        for (const auto& handle : boxs)
            handle->release();

        for (const auto& handle : paginatedForms)
            handle->release();

        for (const auto& handle : scriptForms)
            handle->release();

        for (const auto& chunk : chunks)
            frontend::ir::ChunkCacheRegistry::getInstance().release(chunk.get());

        frontend::runtime::ProcScheduler::getInstance().reset();
        frontend::runtime::ScriptVMRegistry::getInstance().releaseAll();
        frontend::runtime::ScriptHeapRegistry::getInstance().releaseAll();
        frontend::ir::ChunkCacheRegistry::getInstance().releaseAll();
    }

    ll::Expected<std::shared_ptr<CustomFormClass::CustomFormHandle>> GUIManager::getCustomFormUI(const std::string& id, Player& player) {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->forms.find(player.getUuid().asString());
        if (it == this->mImpl->forms.end())
            return ll::makeStringError("Player has no registered forms");

        auto innerIt = it->second.find(id);
        if (innerIt == it->second.end())
            return ll::makeStringError("Form not found for player: " + id);

        return innerIt->second;
    }

    ll::Expected<std::shared_ptr<MessageBoxClass::MessageBoxHandle>> GUIManager::getMessageBoxUI(const std::string& id, Player& player) {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->boxs.find(player.getUuid().asString());
        if (it == this->mImpl->boxs.end())
            return ll::makeStringError("Player has no registered messageboxs");

        auto innerIt = it->second.find(id);
        if (innerIt == it->second.end())
            return ll::makeStringError("MessageBox not found for player: " + id);

        return innerIt->second;
    }

    ll::Expected<std::shared_ptr<PaginatedFormClass::PaginatedFormHandle>> GUIManager::getPaginatedFormUI(const std::string& id, Player& player) {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->paginatedForms.find(player.getUuid().asString());
        if (it == this->mImpl->paginatedForms.end())
            return ll::makeStringError("Player has no registered paginated forms");

        auto innerIt = it->second.find(id);
        if (innerIt == it->second.end())
            return ll::makeStringError("PaginatedForm not found for player: " + id);

        return innerIt->second;
    }

    ll::Expected<std::shared_ptr<ScriptFormClass::ScriptFormHandle>> GUIManager::getScriptFormUI(const std::string& id, Player& player) {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->scriptForms.find(player.getUuid().asString());
        if (it == this->mImpl->scriptForms.end())
            return ll::makeStringError("Player has no registered script forms");

        auto innerIt = it->second.find(id);
        if (innerIt == it->second.end())
            return ll::makeStringError("ScriptForm not found for player: " + id);

        return innerIt->second;
    }

    void GUIManager::registerValue(const std::string& id, ValueCallback callback) {
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->values.insert_or_assign(id, std::move(callback));
    }

    void GUIManager::registerRequest(const std::string& id, RequestCallback callback) {
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->requests.insert_or_assign(id, std::move(callback));
    }

    void GUIManager::registerCallback(const std::string& id, Callback callback) {
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->callbacks.insert_or_assign(id, std::move(callback));
    }

    ll::Expected<frontend::ArrayRef> GUIManager::getValue(const std::string& id, Player& player) {
        ValueCallback callback;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->values.find(id);
            if (it == this->mImpl->values.end())
                return ll::makeStringError("Value not registered: " + id);

            callback = it->second;
        }

        return callback(player);
    }

    ll::Expected<frontend::ArrayRef> GUIManager::getRequest(const std::string& id, frontend::ArrayRef args, Player& player) {
        RequestCallback callback;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->requests.find(id);
            if (it == this->mImpl->requests.end())
                return ll::makeStringError("Request not registered: " + id);

            callback = it->second;
        }

        return callback(std::move(args), player);
    }

    ll::Expected<void> GUIManager::getCallback(const std::string& id, frontend::ArrayRef args, Player& player) {
        Callback callback;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->callbacks.find(id);
            if (it == this->mImpl->callbacks.end())
                return ll::makeStringError("Callback not registered: " + id);

            callback = it->second;
        }

        return callback(std::move(args), player);
    }
}

#pragma pop_macro("MessageBox")
