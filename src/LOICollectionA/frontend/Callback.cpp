#include <string>
#include <memory>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <shared_mutex>
#include <mutex>

#include <ll/api/Expected.h>

#include "LOICollectionA/frontend/Callback.h"

namespace LOICollection::frontend::detail {
    bool matchesArgTypes(const CallbackTypeValues& values, const CallbackTypeArgs& types) {
        if (values.size() != types.size())
            return false;

        for (size_t i = 0; i < values.size(); ++i) {
            bool matched = std::visit([&types, i](auto&& arg) -> bool {
                using T = std::decay_t<decltype(arg)>;

                if constexpr (std::is_same_v<T, int>)
                    return types[i] == ParamType::INT;
                else if constexpr (std::is_same_v<T, float>)
                    return types[i] == ParamType::FLOAT;
                else if constexpr (std::is_same_v<T, std::string>)
                    return types[i] == ParamType::STRING;
                else if constexpr (std::is_same_v<T, bool>)
                    return types[i] == ParamType::BOOL;
                else if constexpr (std::is_same_v<T, ObjectRef>)
                    return types[i] == ParamType::OBJECT;
                else if constexpr (std::is_same_v<T, FunctionRefPtr>)
                    return types[i] == ParamType::FUNCTION;
                else if constexpr (std::is_same_v<T, ArrayRef>)
                    return types[i] == ParamType::ARRAY;
                else
                    return false;
            }, values[i]);

            if (!matched)
                return false;
        }

        return true;
    }

    std::string canonicalSignature(const Signature& sig) {
        std::string out = sig.name + "/" + std::to_string(sig.argsCount) + (sig.isCombination ? "/c" : "/p");
        for (const auto& arg : sig.args)
            out += ":" + std::to_string(static_cast<int>(arg));

        return out;
    }

    std::string canonicalShape(std::vector<std::string> parts) {
        std::sort(parts.begin(), parts.end());

        std::string out;
        for (auto& part : parts)
            out += std::move(part) + "\n";

        return out;
    }
}

namespace LOICollection::frontend {
    using namespace detail;

    std::vector<ParamType> valuesToTypes(const CallbackTypeValues& values, DiagnosticEngine& diagnostics, const SourceLocation& loc) {
        std::vector<ParamType> argTypes;
        for (const auto& arg : values) {
            std::visit([&argTypes, &diagnostics, &loc](auto&& value) {
                using T = std::decay_t<decltype(value)>;

                if constexpr (std::is_same_v<T, int>)
                    argTypes.push_back(ParamType::INT);
                else if constexpr (std::is_same_v<T, float>)
                    argTypes.push_back(ParamType::FLOAT);
                else if constexpr (std::is_same_v<T, std::string>)
                    argTypes.push_back(ParamType::STRING);
                else if constexpr (std::is_same_v<T, bool>)
                    argTypes.push_back(ParamType::BOOL);
                else if constexpr (std::is_same_v<T, ObjectRef>)
                    argTypes.push_back(ParamType::OBJECT);
                else if constexpr (std::is_same_v<T, FunctionRefPtr>)
                    argTypes.push_back(ParamType::FUNCTION);
                else if constexpr (std::is_same_v<T, ArrayRef>)
                    argTypes.push_back(ParamType::ARRAY);
                else if constexpr (std::is_same_v<T, EnumValue>)
                    argTypes.push_back(ParamType::ENUM);
                else if constexpr (std::is_same_v<T, std::monostate>)
                    diagnostics.addError(loc, "Empty optional value cannot be passed to a native callback");
                else
                    diagnostics.addError(loc, "Unsupported argument type");
            }, arg);
        }

        return argTypes;
    }

    struct FunctionCall::Impl {
        mutable std::shared_mutex mMutex;
        std::unordered_map<std::string, std::unordered_map<Signature, CallbackFunc, SignatureHasher>> mFunctions;
        std::unordered_map<std::string, std::unordered_map<Signature, CallbackFuncCombination, SignatureHasher>> mFunctionCombinations;

        uint64_t epoch = 1;
    };

    FunctionCall::FunctionCall() : mImpl(std::make_unique<Impl>()) {}
    FunctionCall::~FunctionCall() = default;

    FunctionCall& FunctionCall::getInstance() {
        static FunctionCall instance;
        return instance;
    }

    void FunctionCall::registerFunction(const std::string& namespaces, const std::string& function, CallbackFunc callback, const CallbackTypeArgs& args) {
        Signature sig{ function, args.size(), args, false };

        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->mFunctions[namespaces][sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void FunctionCall::registerFunction(const std::string& namespaces, const std::string& function, CallbackFuncCombination callback, const CallbackTypeArgs& args) {
        Signature sig{ function, args.size(), args, true };

        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->mFunctionCombinations[namespaces][sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void FunctionCall::unregisterFunction(const std::string& namespaces, const std::string& function, const CallbackTypeArgs& args, bool isCombination) {
        Signature sig{ function, args.size(), args, isCombination };

        std::unique_lock lock(this->mImpl->mMutex);
        if (isCombination) {
            if (const auto it = this->mImpl->mFunctionCombinations.find(namespaces);
                it != this->mImpl->mFunctionCombinations.end())
                it->second.erase(sig);

            ++this->mImpl->epoch;

            return;
        }

        if (const auto it = this->mImpl->mFunctions.find(namespaces); it != this->mImpl->mFunctions.end())
            it->second.erase(sig);

        ++this->mImpl->epoch;
    }

    bool FunctionCall::isRegistered(const std::string& namespaces, const std::string& function, const CallbackTypeArgs& args) const {
        Signature sig{ function, args.size(), args, false };

        std::shared_lock lock(this->mImpl->mMutex);
        if (const auto funcsIt = this->mImpl->mFunctions.find(namespaces); funcsIt != this->mImpl->mFunctions.end())
            if (funcsIt->second.contains(sig))
                return true;

        sig.isCombination = true;
        if (const auto combosIt = this->mImpl->mFunctionCombinations.find(namespaces);
            combosIt != this->mImpl->mFunctionCombinations.end())
            return combosIt->second.contains(sig);

        return false;
    }

    std::vector<std::string> FunctionCall::getNamespaces() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> result;
        result.reserve(this->mImpl->mFunctions.size() + this->mImpl->mFunctionCombinations.size());

        for (const auto& [namespaces, functions] : this->mImpl->mFunctions)
            result.push_back(namespaces);
        for (const auto& [namespaces, functions] : this->mImpl->mFunctionCombinations)
            if (std::find(result.begin(), result.end(), namespaces) == result.end())
                result.push_back(namespaces);

        std::sort(result.begin(), result.end());

        return result;
    }

    std::vector<std::string> FunctionCall::getFunctionNames(const std::string& namespaces) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> result;

        if (const auto it = this->mImpl->mFunctions.find(namespaces); it != this->mImpl->mFunctions.end())
            for (const auto& [sig, callback] : it->second)
                if (std::find(result.begin(), result.end(), sig.name) == result.end())
                    result.push_back(sig.name);

        if (const auto it = this->mImpl->mFunctionCombinations.find(namespaces); it != this->mImpl->mFunctionCombinations.end())
            for (const auto& [sig, callback] : it->second)
                if (std::find(result.begin(), result.end(), sig.name) == result.end())
                    result.push_back(sig.name);

        std::sort(result.begin(), result.end());

        return result;
    }

    std::vector<CallbackTypeArgs> FunctionCall::getFunctionSignatures(const std::string& namespaces, const std::string& function) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;

        if (const auto it = this->mImpl->mFunctions.find(namespaces); it != this->mImpl->mFunctions.end())
            for (const auto& [sig, callback] : it->second)
                if (sig.name == function)
                    result.push_back(sig.args);

        if (const auto it = this->mImpl->mFunctionCombinations.find(namespaces); it != this->mImpl->mFunctionCombinations.end())
            for (const auto& [sig, callback] : it->second)
                if (sig.name == function)
                    result.push_back(sig.args);

        return result;
    }

    std::string FunctionCall::exportShape() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> parts;

        for (const auto& [namespaces, functions] : this->mImpl->mFunctions)
            for (const auto& entry : functions)
                parts.push_back(namespaces + "::" + canonicalSignature(entry.first));

        for (const auto& [namespaces, functions] : this->mImpl->mFunctionCombinations)
            for (const auto& entry : functions)
                parts.push_back(namespaces + "::" + canonicalSignature(entry.first));

        return canonicalShape(std::move(parts));
    }

    ll::Expected<TypedValue> FunctionCall::callFunction(const std::string& namespaces, const std::string& function, const CallbackTypeValues& args, const CallbackTypePlaces& placeholders, DiagnosticEngine& diagnostics, const SourceLocation& loc) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ function, argTypes.size(), std::move(argTypes), false };

        CallbackFunc callback;
        CallbackFuncCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            if (const auto funcsIt = this->mImpl->mFunctions.find(namespaces); funcsIt != this->mImpl->mFunctions.end())
                if (const auto cbIt = funcsIt->second.find(sig); cbIt != funcsIt->second.end()) {
                    callback = cbIt->second;
                    hasCallback = true;
                }

            if (!hasCallback) {
                sig.isCombination = true;
                if (const auto combosIt = this->mImpl->mFunctionCombinations.find(namespaces);
                    combosIt != this->mImpl->mFunctionCombinations.end())
                    if (const auto cbIt = combosIt->second.find(sig); cbIt != combosIt->second.end()) {
                        combination = cbIt->second;
                        hasCombination = true;
                    }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Function callback threw: " + result.error().message());

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Function callback threw: " + result.error().message());

            return result;
        }

        diagnostics.addError(loc, "Function not registered: " + namespaces + "::" + function);
        return TypedValue{};
    }

    ll::Expected<TypedValue> FunctionCall::callFunctionCached(
        const std::string& namespaces, const std::string& function, const CallbackTypeValues& args,
        const CallbackTypePlaces& placeholders, FunctionCallCacheSlot& slot, DiagnosticEngine& diagnostics,
        const SourceLocation& loc
    ) {
        if (slot.valid && slot.namespaces == namespaces && slot.function == function &&
            matchesArgTypes(args, slot.argTypes)) {
            bool fresh = false;
            {
                std::shared_lock lock(this->mImpl->mMutex);
                fresh = slot.epoch == this->mImpl->epoch;
            }

            if (fresh) {
                auto result = slot.isCombination
                    ? slot.combination(args, placeholders)
                    : slot.callback(args);
                if (!result.has_value())
                    return ll::makeStringError("Function callback threw: " + result.error().message());

                return result;
            }
        }

        slot.valid = false;

        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ function, argTypes.size(), argTypes, false };

        CallbackFunc callback;
        CallbackFuncCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        uint64_t epoch = 0;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            epoch = this->mImpl->epoch;
            if (const auto funcsIt = this->mImpl->mFunctions.find(namespaces); funcsIt != this->mImpl->mFunctions.end())
                if (const auto cbIt = funcsIt->second.find(sig); cbIt != funcsIt->second.end()) {
                    callback = cbIt->second;
                    hasCallback = true;
                }

            if (!hasCallback) {
                sig.isCombination = true;
                if (const auto combosIt = this->mImpl->mFunctionCombinations.find(namespaces);
                    combosIt != this->mImpl->mFunctionCombinations.end())
                    if (const auto cbIt = combosIt->second.find(sig); cbIt != combosIt->second.end()) {
                        combination = cbIt->second;
                        hasCombination = true;
                    }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Function callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.namespaces = namespaces;
                slot.function = function;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = false;
                slot.callback = callback;
                slot.valid = true;
            }

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Function callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.namespaces = namespaces;
                slot.function = function;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = true;
                slot.combination = combination;
                slot.valid = true;
            }

            return result;
        }

        diagnostics.addError(loc, "Function not registered: " + namespaces + "::" + function);
        return TypedValue{};
    }

    struct MacroCall::Impl {
        mutable std::shared_mutex mMutex;
        std::unordered_map<Signature, CallbackFunc, SignatureHasher> mMacros;
        std::unordered_map<Signature, CallbackFuncCombination, SignatureHasher> mMacroCombinations;
    };

    MacroCall::MacroCall() : mImpl(std::make_unique<Impl>()) {}
    MacroCall::~MacroCall() = default;

    MacroCall& MacroCall::getInstance() {
        static MacroCall instance;
        return instance;
    }

    void MacroCall::registerMacro(const std::string& name, CallbackFunc callback, const CallbackTypeArgs& args) {
        Signature sig{ name, args.size(), args, false };

        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->mMacros[sig] = std::move(callback);
    }

    void MacroCall::registerMacro(const std::string& name, CallbackFuncCombination callback, const CallbackTypeArgs& args) {
        Signature sig{ name, args.size(), args, true };

        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->mMacroCombinations[sig] = std::move(callback);
    }

    void MacroCall::unregisterMacro(const std::string& name, const CallbackTypeArgs& args, bool isCombination) {
        Signature sig{ name, args.size(), args, isCombination };

        std::unique_lock lock(this->mImpl->mMutex);
        if (isCombination) {
            this->mImpl->mMacroCombinations.erase(sig);

            return;
        }

        this->mImpl->mMacros.erase(sig);
    }

    bool MacroCall::isRegistered(const std::string& name, const CallbackTypeArgs& args) const {
        Signature sig{ name, args.size(), args, false };

        std::shared_lock lock(this->mImpl->mMutex);
        bool result = this->mImpl->mMacros.find(sig) != this->mImpl->mMacros.end();

        sig.isCombination = true;
        return result || this->mImpl->mMacroCombinations.find(sig) != this->mImpl->mMacroCombinations.end();
    }

    std::vector<std::string> MacroCall::getMacroNames() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> result;

        for (const auto& [sig, callback] : this->mImpl->mMacros)
            if (std::find(result.begin(), result.end(), sig.name) == result.end())
                result.push_back(sig.name);

        for (const auto& [sig, callback] : this->mImpl->mMacroCombinations)
            if (std::find(result.begin(), result.end(), sig.name) == result.end())
                result.push_back(sig.name);

        std::sort(result.begin(), result.end());

        return result;
    }

    std::vector<CallbackTypeArgs> MacroCall::getMacroSignatures(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;

        for (const auto& [sig, callback] : this->mImpl->mMacros)
            if (sig.name == name)
                result.push_back(sig.args);

        for (const auto& [sig, callback] : this->mImpl->mMacroCombinations)
            if (sig.name == name)
                result.push_back(sig.args);

        return result;
    }

    std::string MacroCall::exportShape() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> parts;

        for (const auto& entry : this->mImpl->mMacros)
            parts.push_back("macro " + canonicalSignature(entry.first));

        for (const auto& entry : this->mImpl->mMacroCombinations)
            parts.push_back("macro " + canonicalSignature(entry.first));

        return canonicalShape(std::move(parts));
    }

    ll::Expected<TypedValue> MacroCall::callMacro(const std::string& name, const CallbackTypeValues& args, const CallbackTypePlaces& placeholders, DiagnosticEngine& diagnostics, const SourceLocation& loc) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ name, argTypes.size(), std::move(argTypes), false };

        CallbackFunc callback;
        CallbackFuncCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            if (const auto it = this->mImpl->mMacros.find(sig); it != this->mImpl->mMacros.end()) {
                callback = it->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (const auto combIt = this->mImpl->mMacroCombinations.find(sig); combIt != this->mImpl->mMacroCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                }
            }
        }

        if (!hasCallback && !hasCombination) {
            diagnostics.addError(loc, "Macro not registered: " + name);
            return TypedValue{};
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Macro callback threw: " + result.error().message());

            return result;
        }

        auto result = combination(args, placeholders);
        if (!result.has_value())
            return ll::makeStringError("Macro callback threw: " + result.error().message());

        return result;
    }

    struct ClassCall::Impl {
        struct NativeClassInfo {
            std::vector<std::string> fields;
            FieldLayoutPtr layout;
            std::unordered_map<std::string, ValueNode::ValueType> fieldDefaults;
            std::vector<std::string> staticFields;
            std::unordered_map<std::string, ValueNode::ValueType> staticFieldValues;
            std::unordered_map<Signature, NativeConstructor, SignatureHasher> constructors;
            std::unordered_map<Signature, NativeConstructorCombination, SignatureHasher> constructorCombinations;
            std::unordered_map<Signature, NativeMethod, SignatureHasher> methods;
            std::unordered_map<Signature, NativeMethodCombination, SignatureHasher> methodCombinations;
            std::unordered_map<Signature, NativeStaticMethod, SignatureHasher> staticMethods;
            std::unordered_map<Signature, NativeStaticMethodCombination, SignatureHasher> staticMethodCombinations;
            std::unordered_map<Signature, NativeValueMethod, SignatureHasher> valueMethods;
            std::unordered_map<std::string, NativeOperator> operators;
        };

        mutable std::shared_mutex mMutex;
        std::unordered_map<std::string, NativeClassInfo> classes;

        uint64_t epoch = 1;

        static void syncLayout(NativeClassInfo& info) {
            info.layout = std::make_shared<const FieldLayout>(info.fields);
        }

        static ObjectRef instantiate(const std::string& name, const NativeClassInfo& info) {
            auto obj = std::make_shared<Object>();
            obj->className = name;
            obj->classIndex = -1;
            obj->layout = info.layout;
            obj->resize(info.fields.size());

            for (size_t i = 0; i < info.fields.size(); ++i) {
                auto defaultIt = info.fieldDefaults.find(info.fields[i]);
                obj->slots[i] = defaultIt == info.fieldDefaults.end() ? ValueNode::ValueType{} : defaultIt->second;
            }

            return obj;
        }
    };

    ClassCall::ClassCall() : mImpl(std::make_unique<Impl>()) {}
    ClassCall::~ClassCall() = default;

    ClassCall& ClassCall::getInstance() {
        static ClassCall instance;
        return instance;
    }

    FieldLayoutPtr ClassCall::layoutOf(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(name);
        return it == this->mImpl->classes.end() ? nullptr : it->second.layout;
    }

    void Object::adoptLayout() {
        if (this->layout)
            return;

        FieldLayoutPtr adopted = ClassCall::getInstance().layoutOf(this->className);
        this->layout = adopted
            ? std::move(adopted)
            : std::make_shared<const FieldLayout>(std::vector<std::string>{});

        this->slots.resize(this->layout->names.size());
    }

    void ClassCall::registerClass(const std::string& name, const std::vector<std::string>& fields) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& info = this->mImpl->classes[name];
        info.fields = fields;
        info.fieldDefaults.clear();

        for (const auto& field : fields)
            info.fieldDefaults[field] = 0;

        Impl::syncLayout(info);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerConstructor(const std::string& name, NativeConstructor callback, const CallbackTypeArgs& args) {
        Signature sig{ name, args.size(), args, false };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[name].constructors[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerConstructor(const std::string& name, NativeConstructorCombination callback, const CallbackTypeArgs& args) {
        Signature sig{ name, args.size(), args, true };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[name].constructorCombinations[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerMethod(const std::string& className, const std::string& method, NativeMethod callback, const CallbackTypeArgs& args) {
        Signature sig{ method, args.size(), args, false };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].methods[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerMethod(const std::string& className, const std::string& method, NativeMethodCombination callback, const CallbackTypeArgs& args) {
        Signature sig{ method, args.size(), args, true };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].methodCombinations[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerStaticMethod(const std::string& className, const std::string& method, NativeStaticMethod callback, const CallbackTypeArgs& args) {
        Signature sig{ method, args.size(), args, false };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].staticMethods[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerStaticMethod(const std::string& className, const std::string& method, NativeStaticMethodCombination callback, const CallbackTypeArgs& args) {
        Signature sig{ method, args.size(), args, true };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].staticMethodCombinations[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerField(const std::string& className, const std::string& field) {
        this->registerField(className, field, 0);
    }

    void ClassCall::registerField(const std::string& className, const std::string& field, const TypedValue& defaultValue) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& info = this->mImpl->classes[className];
        if (std::ranges::find(info.fields, field) == info.fields.end()) {
            info.fields.push_back(field);
            Impl::syncLayout(info);
        }

        info.fieldDefaults[field] = defaultValue;
        ++this->mImpl->epoch;
    }

    void ClassCall::registerStaticField(const std::string& className, const std::string& field) {
        this->registerStaticField(className, field, 0);
    }

    void ClassCall::registerStaticField(const std::string& className, const std::string& field, const TypedValue& defaultValue) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto& info = this->mImpl->classes[className];
        if (std::ranges::find(info.staticFields, field) == info.staticFields.end())
            info.staticFields.push_back(field);

        info.staticFieldValues[field] = defaultValue;
        ++this->mImpl->epoch;
    }

    void ClassCall::registerValueMethod(const std::string& className, const std::string& method, NativeValueMethod callback, const CallbackTypeArgs& args) {
        Signature sig{ method, args.size(), args, false };
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].valueMethods[sig] = std::move(callback);
        ++this->mImpl->epoch;
    }

    void ClassCall::registerOperator(const std::string& className, const std::string& op, NativeOperator callback) {
        std::unique_lock lock(this->mImpl->mMutex);
        this->mImpl->classes[className].operators[op] = std::move(callback);
        ++this->mImpl->epoch;
    }

    bool ClassCall::isRegistered(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        return this->mImpl->classes.find(name) != this->mImpl->classes.end();
    }

    bool ClassCall::hasOperator(const std::string& className, const std::string& op) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return false;

        return it->second.operators.find(op) != it->second.operators.end();
    }

    bool ClassCall::hasField(const std::string& name, const std::string& field) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(name);
        if (it == this->mImpl->classes.end())
            return false;

        const auto& fields = it->second.fields;
        return std::ranges::find(fields, field) != fields.end();
    }

    bool ClassCall::hasStaticField(const std::string& name, const std::string& field) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(name);
        if (it == this->mImpl->classes.end())
            return false;

        const auto& fields = it->second.staticFields;
        return std::ranges::find(fields, field) != fields.end();
    }

    std::vector<std::string> ClassCall::getFields(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(name);
        return it == this->mImpl->classes.end() ? std::vector<std::string>{} : it->second.fields;
    }

    std::vector<std::string> ClassCall::getStaticFields(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(name);
        return it == this->mImpl->classes.end() ? std::vector<std::string>{} : it->second.staticFields;
    }

    std::vector<std::string> ClassCall::getMethodNames(const std::string& className) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> result;

        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return result;

        const auto append = [&result](const auto& methods) {
            for (const auto& [sig, callback] : methods)
                if (std::find(result.begin(), result.end(), sig.name) == result.end())
                    result.push_back(sig.name);
        };

        append(it->second.methods);
        append(it->second.methodCombinations);
        append(it->second.staticMethods);
        append(it->second.staticMethodCombinations);
        append(it->second.valueMethods);

        std::sort(result.begin(), result.end());

        return result;
    }

    std::vector<CallbackTypeArgs> ClassCall::getConstructorSignatures(const std::string& name) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;
        auto it = this->mImpl->classes.find(name);
        if (it == this->mImpl->classes.end())
            return result;

        for (const auto& [sig, callback] : it->second.constructors)
            result.push_back(sig.args);
        for (const auto& [sig, callback] : it->second.constructorCombinations)
            result.push_back(sig.args);

        return result;
    }

    std::vector<CallbackTypeArgs> ClassCall::getMethodSignatures(const std::string& className, const std::string& method) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return result;

        for (const auto& [sig, callback] : it->second.methods) {
            if (sig.name == method)
                result.push_back(sig.args);
        }

        for (const auto& [sig, callback] : it->second.methodCombinations) {
            if (sig.name == method)
                result.push_back(sig.args);
        }

        return result;
    }

    std::vector<CallbackTypeArgs> ClassCall::getStaticMethodSignatures(const std::string& className, const std::string& method) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return result;

        for (const auto& [sig, callback] : it->second.staticMethods) {
            if (sig.name == method)
                result.push_back(sig.args);
        }

        for (const auto& [sig, callback] : it->second.staticMethodCombinations) {
            if (sig.name == method)
                result.push_back(sig.args);
        }

        return result;
    }

    std::vector<CallbackTypeArgs> ClassCall::getValueMethodSignatures(const std::string& className, const std::string& method) const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<CallbackTypeArgs> result;
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return result;

        for (const auto& [sig, callback] : it->second.valueMethods) {
            if (sig.name == method)
                result.push_back(sig.args);
        }

        return result;
    }

    std::vector<std::string> ClassCall::getClassNames() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> names;
        names.reserve(this->mImpl->classes.size());
        for (const auto& [name, info] : this->mImpl->classes)
            names.push_back(name);
        return names;
    }

    std::string ClassCall::exportShape() const {
        std::shared_lock lock(this->mImpl->mMutex);
        std::vector<std::string> parts;

        for (const auto& [name, info] : this->mImpl->classes) {
            for (const auto& field : info.fields)
                parts.push_back("field " + name + "." + field);

            for (const auto& field : info.staticFields)
                parts.push_back("staticField " + name + "." + field);

            for (const auto& entry : info.constructors)
                parts.push_back("constructor " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.constructorCombinations)
                parts.push_back("constructor " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.methods)
                parts.push_back("method " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.methodCombinations)
                parts.push_back("method " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.staticMethods)
                parts.push_back("staticMethod " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.staticMethodCombinations)
                parts.push_back("staticMethod " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.valueMethods)
                parts.push_back("valueMethod " + name + " " + canonicalSignature(entry.first));

            for (const auto& entry : info.operators)
                parts.push_back("operator " + name + " " + entry.first);
        }

        return canonicalShape(std::move(parts));
    }

    ll::Expected<TypedValue> ClassCall::getStaticField(const std::string& className, const std::string& field) const {
        std::shared_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

        auto valueIt = it->second.staticFieldValues.find(field);
        if (valueIt == it->second.staticFieldValues.end())
            return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

        return valueIt->second;
    }

    void ClassCall::setStaticField(const std::string& className, const std::string& field, const TypedValue& value) {
        std::unique_lock lock(this->mImpl->mMutex);
        auto it = this->mImpl->classes.find(className);
        if (it == this->mImpl->classes.end())
            return;

        if (std::ranges::find(it->second.staticFields, field) == it->second.staticFields.end())
            return;

        it->second.staticFieldValues[field] = value;
    }

    ll::Expected<ObjectRef> ClassCall::create(
        const std::string& name, const CallbackTypeValues& args, const CallbackTypePlaces& placeholders,
        DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ name, argTypes.size(), argTypes, false };

        NativeConstructor callback;
        NativeConstructorCombination combination;
        ObjectRef object;
        bool hasCallback = false;
        bool hasCombination = false;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->classes.find(name);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto ctorIt = info.constructors.find(sig); ctorIt != info.constructors.end()) {
                callback = ctorIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.constructorCombinations.find(sig); combIt != info.constructorCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                } else if (info.constructors.empty() && info.constructorCombinations.empty() && args.empty()) {
                    object = Impl::instantiate(name, info);
                }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Constructor callback threw: " + result.error().message());

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Constructor callback threw: " + result.error().message());

            return result;
        }

        if (object)
            return object;

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callMethod(
        const std::string& className, const std::string& method, const CallbackTypeValues& args,
        const ObjectRef& object, const CallbackTypePlaces& placeholders, DiagnosticEngine& diagnostics,
        const SourceLocation& loc
    ) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), argTypes, false };

        NativeMethod callback;
        NativeMethodCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto methodIt = info.methods.find(sig); methodIt != info.methods.end()) {
                callback = methodIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.methodCombinations.find(sig); combIt != info.methodCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                }
            }
        }

        if (hasCallback) {
            auto result = callback(object, args);
            if (!result.has_value())
                return ll::makeStringError("Method callback threw: " + result.error().message());

            return result;
        }

        if (hasCombination) {
            auto result = combination(object, args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Method callback threw: " + result.error().message());

            return result;
        }

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callStaticMethod(
        const std::string& className, const std::string& method, const CallbackTypeValues& args,
        const CallbackTypePlaces& placeholders, DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), argTypes, false };

        NativeStaticMethod callback;
        NativeStaticMethodCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto methodIt = info.staticMethods.find(sig); methodIt != info.staticMethods.end()) {
                callback = methodIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.staticMethodCombinations.find(sig); combIt != info.staticMethodCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Static method callback threw: " + result.error().message());

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Static method callback threw: " + result.error().message());

            return result;
        }

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callValueMethod(
        const std::string& className, const std::string& method, const TypedValue& self, const CallbackTypeValues& args,
        DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), std::move(argTypes), false };

        NativeValueMethod callback;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto methodIt = it->second.valueMethods.find(sig);
            if (methodIt == it->second.valueMethods.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            callback = methodIt->second;
        }

        auto result = callback(self, args);
        if (!result.has_value())
            return ll::makeStringError("Value method callback threw: " + result.error().message());

        return result;
    }

    ll::Expected<TypedValue> ClassCall::callOperator(
        const std::string& className, const std::string& op, const TypedValue& left, const TypedValue& right,
        DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        NativeOperator callback;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end()) {
                diagnostics.addError(loc, "Unknown class in operator overload: " + className);
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
            }

            auto opIt = it->second.operators.find(op);
            if (opIt == it->second.operators.end()) {
                diagnostics.addError(loc, "Class '" + className + "' has no overload for operator '" + op + "'");
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
            }

            callback = opIt->second;
        }

        auto result = callback(left, right);
        if (!result.has_value())
            return ll::makeStringError("Operator callback threw: " + result.error().message());

        return result;
    }

    ll::Expected<ObjectRef> ClassCall::createCached(
        const std::string& name, const CallbackTypeValues& args, const CallbackTypePlaces& placeholders,
        NativeConstructorCacheSlot& slot, DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        if (slot.valid && slot.className == name && matchesArgTypes(args, slot.argTypes)) {
            bool fresh = false;
            {
                std::shared_lock lock(this->mImpl->mMutex);
                fresh = slot.epoch == this->mImpl->epoch;
            }

            if (fresh) {
                auto result = slot.isCombination
                    ? slot.combination(args, placeholders)
                    : slot.callback(args);
                if (!result.has_value())
                    return ll::makeStringError("Constructor callback threw: " + result.error().message());

                return result;
            }
        }

        slot.valid = false;

        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ name, argTypes.size(), argTypes, false };

        NativeConstructor callback;
        NativeConstructorCombination combination;
        ObjectRef object;
        bool hasCallback = false;
        bool hasCombination = false;
        uint64_t epoch = 0;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            epoch = this->mImpl->epoch;
            auto it = this->mImpl->classes.find(name);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto ctorIt = info.constructors.find(sig); ctorIt != info.constructors.end()) {
                callback = ctorIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.constructorCombinations.find(sig); combIt != info.constructorCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                } else if (info.constructors.empty() && info.constructorCombinations.empty() && args.empty()) {
                    object = Impl::instantiate(name, info);
                }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Constructor callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = name;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = false;
                slot.callback = callback;
                slot.valid = true;
            }

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Constructor callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = name;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = true;
                slot.combination = combination;
                slot.valid = true;
            }

            return result;
        }

        if (object)
            return object;

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callMethodCached(
        const std::string& className, const std::string& method, const CallbackTypeValues& args,
        const ObjectRef& object, const CallbackTypePlaces& placeholders, NativeMethodCacheSlot& slot,
        DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        if (slot.valid && slot.className == className && slot.method == method &&
            matchesArgTypes(args, slot.argTypes)) {
            bool fresh = false;
            {
                std::shared_lock lock(this->mImpl->mMutex);
                fresh = slot.epoch == this->mImpl->epoch;
            }

            if (fresh) {
                auto result = slot.isCombination
                    ? slot.combination(object, args, placeholders)
                    : slot.callback(object, args);
                if (!result.has_value())
                    return ll::makeStringError("Method callback threw: " + result.error().message());

                return result;
            }
        }

        slot.valid = false;

        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), argTypes, false };

        NativeMethod callback;
        NativeMethodCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        uint64_t epoch = 0;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            epoch = this->mImpl->epoch;
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto methodIt = info.methods.find(sig); methodIt != info.methods.end()) {
                callback = methodIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.methodCombinations.find(sig); combIt != info.methodCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                }
            }
        }

        if (hasCallback) {
            auto result = callback(object, args);
            if (!result.has_value())
                return ll::makeStringError("Method callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = className;
                slot.method = method;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = false;
                slot.callback = callback;
                slot.valid = true;
            }

            return result;
        }

        if (hasCombination) {
            auto result = combination(object, args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Method callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = className;
                slot.method = method;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = true;
                slot.combination = combination;
                slot.valid = true;
            }

            return result;
        }

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callStaticMethodCached(
        const std::string& className, const std::string& method, const CallbackTypeValues& args,
        const CallbackTypePlaces& placeholders, NativeStaticMethodCacheSlot& slot,
        DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        if (slot.valid && slot.className == className && slot.method == method &&
            matchesArgTypes(args, slot.argTypes)) {
            bool fresh = false;
            {
                std::shared_lock lock(this->mImpl->mMutex);
                fresh = slot.epoch == this->mImpl->epoch;
            }

            if (fresh) {
                auto result = slot.isCombination
                    ? slot.combination(args, placeholders)
                    : slot.callback(args);
                if (!result.has_value())
                    return ll::makeStringError("Static method callback threw: " + result.error().message());

                return result;
            }
        }

        slot.valid = false;

        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), argTypes, false };

        NativeStaticMethod callback;
        NativeStaticMethodCombination combination;
        bool hasCallback = false;
        bool hasCombination = false;
        uint64_t epoch = 0;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            epoch = this->mImpl->epoch;
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto& info = it->second;
            if (auto methodIt = info.staticMethods.find(sig); methodIt != info.staticMethods.end()) {
                callback = methodIt->second;
                hasCallback = true;
            } else {
                sig.isCombination = true;
                if (auto combIt = info.staticMethodCombinations.find(sig); combIt != info.staticMethodCombinations.end()) {
                    combination = combIt->second;
                    hasCombination = true;
                }
            }
        }

        if (hasCallback) {
            auto result = callback(args);
            if (!result.has_value())
                return ll::makeStringError("Static method callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = className;
                slot.method = method;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = false;
                slot.callback = callback;
                slot.valid = true;
            }

            return result;
        }

        if (hasCombination) {
            auto result = combination(args, placeholders);
            if (!result.has_value())
                return ll::makeStringError("Static method callback threw: " + result.error().message());

            if (argTypes.size() == args.size()) {
                slot.className = className;
                slot.method = method;
                slot.argTypes = std::move(argTypes);
                slot.epoch = epoch;
                slot.isCombination = true;
                slot.combination = combination;
                slot.valid = true;
            }

            return result;
        }

        return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));
    }

    ll::Expected<TypedValue> ClassCall::callValueMethodCached(
        const std::string& className, const std::string& method, const TypedValue& self, const CallbackTypeValues& args,
        NativeValueMethodCacheSlot& slot, DiagnosticEngine& diagnostics, const SourceLocation& loc
    ) {
        if (slot.valid && slot.className == className && slot.method == method &&
            matchesArgTypes(args, slot.argTypes)) {
            bool fresh = false;
            {
                std::shared_lock lock(this->mImpl->mMutex);
                fresh = slot.epoch == this->mImpl->epoch;
            }

            if (fresh) {
                auto result = slot.callback(self, args);
                if (!result.has_value())
                    return ll::makeStringError("Value method callback threw: " + result.error().message());

                return result;
            }
        }

        slot.valid = false;

        std::vector<ParamType> argTypes = valuesToTypes(args, diagnostics, loc);
        Signature sig{ method, argTypes.size(), std::move(argTypes), false };

        NativeValueMethod callback;
        uint64_t epoch = 0;
        {
            std::shared_lock lock(this->mImpl->mMutex);
            epoch = this->mImpl->epoch;
            auto it = this->mImpl->classes.find(className);
            if (it == this->mImpl->classes.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            auto methodIt = it->second.valueMethods.find(sig);
            if (methodIt == it->second.valueMethods.end())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::invalid_argument));

            callback = methodIt->second;
        }

        auto result = callback(self, args);
        if (!result.has_value())
            return ll::makeStringError("Value method callback threw: " + result.error().message());

        if (sig.args.size() == args.size()) {
            slot.className = className;
            slot.method = method;
            slot.argTypes = sig.args;
            slot.epoch = epoch;
            slot.callback = callback;
            slot.valid = true;
        }

        return result;
    }
}
