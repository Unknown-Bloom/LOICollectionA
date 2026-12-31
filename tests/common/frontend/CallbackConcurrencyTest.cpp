#include <gtest/gtest.h>

#include <atomic>
#include <memory>
#include <string>

#include <ll/api/Expected.h>

#include "common/TestSupport.h"

#include "LOICollectionA/frontend/Callback.h"

using namespace LOICollection::frontend;

TEST(FunctionCallConcurrencyTest, ConcurrentRegistrationAndCachedCallStayConsistent) {
    auto& fc = FunctionCall::getInstance();
    const std::string ns = "conc_fc_ns";
    const CallbackTypeArgs sig = { ParamType::INT };

    fc.registerFunction(ns, "echo", [](const CallbackTypeValues& v) -> TypedValue {
        return std::get<int>(v[0]);
    }, sig);

    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(6, [&](std::size_t thread) {
        if (thread < 2) {
            for (int i = 0; i < 400; ++i) {
                fc.registerFunction(ns, "echo", [](const CallbackTypeValues& v) -> TypedValue {
                    return std::get<int>(v[0]) + 1;
                }, sig);
                fc.registerFunction(ns, "echo", [](const CallbackTypeValues& v) -> TypedValue {
                    return std::get<int>(v[0]);
                }, sig);
            }
            return;
        }

        FunctionCallCacheSlot slot;
        DiagnosticEngine diagnostics;

        for (int i = 0; i < 1000; ++i) {
            CallbackTypeValues args = { i };

            auto result = fc.callFunctionCached(ns, "echo", args, {}, slot, diagnostics);
            if (!result.has_value() || diagnostics.hasErrors()) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const int value = std::get<int>(result.value());
            if (value != i && value != i + 1)
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    fc.unregisterFunction(ns, "echo", sig, false);
    EXPECT_FALSE(fc.isRegistered(ns, "echo", sig));
}

TEST(MacroCallConcurrencyTest, ConcurrentRegistrationAndCallStayConsistent) {
    auto& mc = MacroCall::getInstance();
    const CallbackTypeArgs sig = { ParamType::INT };
    const std::string name = "conc_macro";

    mc.registerMacro(name, [](const CallbackTypeValues& v) -> TypedValue {
        return std::get<int>(v[0]);
    }, sig);

    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(4, [&](std::size_t thread) {
        if (thread == 0) {
            for (int i = 0; i < 500; ++i) {
                mc.registerMacro(name, [](const CallbackTypeValues& v) -> TypedValue {
                    return std::get<int>(v[0]) + 1;
                }, sig);
                mc.registerMacro(name, [](const CallbackTypeValues& v) -> TypedValue {
                    return std::get<int>(v[0]);
                }, sig);
            }
            return;
        }

        DiagnosticEngine diagnostics;

        for (int i = 0; i < 800; ++i) {
            CallbackTypeValues args = { i };

            auto result = mc.callMacro(name, args, {}, diagnostics);
            if (!result.has_value() || diagnostics.hasErrors()) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const int value = std::get<int>(result.value());
            if (value != i && value != i + 1)
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    mc.unregisterMacro(name, sig, false);
    EXPECT_FALSE(mc.isRegistered(name, sig));
}

TEST(ClassCallConcurrencyTest, ConcurrentRegistrationAndCachedCallsStayConsistent) {
    auto& cc = ClassCall::getInstance();
    const std::string name = "ConcBox";

    cc.registerClass(name, { "value" });
    cc.registerConstructor(name, [name](const CallbackTypeValues& args) -> ll::Expected<ObjectRef> {
        auto object = std::make_shared<Object>();
        object->className = name;
        object->assign("value", std::get<int>(args[0]));

        return object;
    }, { ParamType::INT });
    cc.registerMethod(name, "get", [](const ObjectRef& self, const CallbackTypeValues&) -> TypedValue {
        return *self->find("value");
    }, {});
    cc.registerStaticMethod(name, "double", [](const CallbackTypeValues& args) -> TypedValue {
        return std::get<int>(args[0]) * 2;
    }, { ParamType::INT });

    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(6, [&](std::size_t thread) {
        if (thread < 2) {
            for (int i = 0; i < 300; ++i) {
                cc.registerMethod(name, "get", [](const ObjectRef& self, const CallbackTypeValues&) -> TypedValue {
                    return *self->find("value");
                }, {});
                cc.registerStaticMethod(name, "double", [](const CallbackTypeValues& args) -> TypedValue {
                    return std::get<int>(args[0]) * 2;
                }, { ParamType::INT });
            }
            return;
        }

        NativeConstructorCacheSlot constructorSlot;
        NativeMethodCacheSlot methodSlot;
        NativeStaticMethodCacheSlot staticSlot;
        DiagnosticEngine diagnostics;

        for (int i = 0; i < 500; ++i) {
            CallbackTypeValues args = { i };

            auto object = cc.createCached(name, args, {}, constructorSlot, diagnostics);
            if (!object.has_value() || diagnostics.hasErrors()) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto value = cc.callMethodCached(name, "get", {}, *object, {}, methodSlot, diagnostics);
            if (!value.has_value() || diagnostics.hasErrors() || std::get<int>(value.value()) != i) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto doubled = cc.callStaticMethodCached(name, "double", args, {}, staticSlot, diagnostics);
            if (!doubled.has_value() || diagnostics.hasErrors() || std::get<int>(doubled.value()) != i * 2)
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);
}
