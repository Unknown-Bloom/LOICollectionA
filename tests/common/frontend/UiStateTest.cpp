#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <string>

#include "common/frontend/CommonTest.h"

#include "LOICollectionA/frontend/runtime/UiState.h"
#include "LOICollectionA/frontend/stdlib/ObservableStringClass.h"

using namespace LOICollection::frontend;

namespace {
    void run(const std::shared_ptr<GlobalsTable>& globals, const std::string& source) {
        DiagnosticEngine diagnostics;
        auto chunk = compile(source, diagnostics);
        if (!chunk || diagnostics.hasErrors())
            throw std::runtime_error(diagnostics.getErrorMessage());

        ir::VM vm(diagnostics, globals);
        [[maybe_unused]] auto result = vm.run(chunk, Context{});
        if (diagnostics.hasErrors())
            throw std::runtime_error(diagnostics.getErrorMessage());
    }

    ObjectRef objectOf(const std::shared_ptr<GlobalsTable>& globals, const std::string& name) {
        const auto it = globals->find(name);
        if (it == globals->end() || !std::holds_alternative<ObjectRef>(it->second))
            throw std::runtime_error("Missing object global: " + name);

        return std::get<ObjectRef>(it->second);
    }

    std::string textOf(const std::shared_ptr<GlobalsTable>& globals, const std::string& name) {
        const auto it = globals->find(name);
        if (it == globals->end() || !std::holds_alternative<std::string>(it->second))
            throw std::runtime_error("Missing string global: " + name);

        return std::get<std::string>(it->second);
    }

    std::string observableText(const std::shared_ptr<GlobalsTable>& globals, const std::string& name) {
        const auto object = objectOf(globals, name);
        const auto* handle = static_cast<ObservableStringClass::ObservableStringHandle*>(object->native.get());
        return handle->base->getData();
    }
}

TEST(UiStateTest, TopLevelObservableKeepsIdentityAndValue) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let title = new ObservableString(\"initial\", true); title.setData(\"edited\");");
    auto first = objectOf(globals, "title");

    run(globals, "let title = new ObservableString(\"reset\", true); let seen = title.getData();");
    auto second = objectOf(globals, "title");

    EXPECT_EQ(first.get(), second.get());
    EXPECT_EQ(textOf(globals, "seen"), "edited");
}

TEST(UiStateTest, TopLevelObservablesAreKeyedByVariableName) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let left = new ObservableString(\"a\", true); left.setData(\"left\");");
    auto left = objectOf(globals, "left");

    run(globals, "let right = new ObservableString(\"b\", true); right.setData(\"right\");");
    auto right = objectOf(globals, "right");

    run(globals,
        "let left = new ObservableString(\"x\", true); "
        "let right = new ObservableString(\"y\", true); "
        "let seenLeft = left.getData(); "
        "let seenRight = right.getData();");

    EXPECT_EQ(objectOf(globals, "left").get(), left.get());
    EXPECT_EQ(objectOf(globals, "right").get(), right.get());
    EXPECT_NE(left.get(), right.get());
    EXPECT_EQ(textOf(globals, "seenLeft"), "left");
    EXPECT_EQ(textOf(globals, "seenRight"), "right");
}

TEST(UiStateTest, ExplicitKeySharesStateAcrossVariableNames) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let source = new ObservableString(\"initial\", true, \"shared.key\"); source.setData(\"kept\");");
    auto bound = objectOf(globals, "source");

    run(globals,
        "let target = new ObservableString(\"reset\", true, \"shared.key\"); "
        "let fresh = new ObservableString(\"fresh\", true); "
        "let seen = target.getData();");

    EXPECT_EQ(objectOf(globals, "target").get(), bound.get());
    EXPECT_EQ(textOf(globals, "seen"), "kept");
    EXPECT_EQ(observableText(globals, "fresh"), "fresh");
}

TEST(UiStateTest, ExplicitKeyWorksForFunctionLocals) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals,
        "func edit() -> void { "
        "    let field = new ObservableString(\"initial\", true, \"local.field\"); "
        "    field.setData(\"edited\"); "
        "} "
        "edit();");

    run(globals,
        "let seen = \"\"; "
        "func read() -> void { "
        "    let field = new ObservableString(\"reset\", true, \"local.field\"); "
        "    seen = field.getData(); "
        "} "
        "read();");

    EXPECT_EQ(textOf(globals, "seen"), "edited");
}

TEST(UiStateTest, EmptyKeyDisablesPersistence) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let temporary = new ObservableString(\"one\", true, \"\"); temporary.setData(\"edited\");");
    run(globals, "let temporary = new ObservableString(\"fresh\", true, \"\"); let seen = temporary.getData();");

    EXPECT_EQ(textOf(globals, "seen"), "fresh");
    EXPECT_EQ(globals->uiState->size(), 0u);
}

TEST(UiStateTest, TypeChangeReplacesPersistentCell) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let value = new ObservableBoolean(true, true); value.setData(false);");
    auto oldValue = objectOf(globals, "value");

    run(globals, "let value = new ObservableString(\"fresh\", true); let seen = value.getData();");
    auto newValue = objectOf(globals, "value");

    EXPECT_NE(oldValue.get(), newValue.get());
    EXPECT_EQ(newValue->className, "ObservableString");
    EXPECT_EQ(textOf(globals, "seen"), "fresh");
    EXPECT_EQ(globals->uiState->size(), 1u);
}

TEST(UiStateTest, ConditionalTopLevelDeclarationPersists) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals,
        "if (true) [ "
        "    let field = new ObservableString(\"initial\", true); "
        "    field.setData(\"edited\"); "
        "]");

    run(globals,
        "if (true) [ "
        "    let field = new ObservableString(\"reset\", true); "
        "    let seen = field.getData(); "
        "]");

    EXPECT_EQ(textOf(globals, "seen"), "edited");
}

TEST(UiStateTest, UnusedCellSurvivesRunsWithoutDeclaration) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let field = new ObservableString(\"initial\", true); field.setData(\"kept\");");
    run(globals, "let unrelated = 1;");
    run(globals, "let field = new ObservableString(\"reset\", true); let seen = field.getData();");

    EXPECT_EQ(textOf(globals, "seen"), "kept");
}

TEST(UiStateTest, GlobalValueIsNeverPersisted) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals, "let flag = new GlobalValue(); flag.value = true;");
    auto first = objectOf(globals, "flag");

    run(globals, "let flag = new GlobalValue(); flag.value = false; let seen = flag.value;");
    auto second = objectOf(globals, "flag");

    EXPECT_NE(first.get(), second.get());
    EXPECT_EQ(globals->uiState->size(), 0u);
    ASSERT_TRUE(std::holds_alternative<bool>(globals->at("seen")));
    EXPECT_FALSE(std::get<bool>(globals->at("seen")));
}

TEST(UiStateTest, OldClosuresUpdateReusedObservable) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals,
        "let status = new ObservableString(\"idle\", true); "
        "let update = func (value: string) -> void { status.setData(value); }; "
        "let read = func () -> string { return status.getData(); };");

    auto update = std::get<FunctionRefPtr>(globals->at("update"));
    auto read = std::get<FunctionRefPtr>(globals->at("read"));

    run(globals,
        "let status = new ObservableString(\"reset\", true); "
        "let probe = func () -> string { return status.getData(); };");
    auto probe = std::get<FunctionRefPtr>(globals->at("probe"));

    DiagnosticEngine diagnostics;
    [[maybe_unused]] auto updated = ir::VM::callFunctionRef(update, { std::string("from old closure") }, {}, diagnostics);
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();

    auto observed = ir::VM::callFunctionRef(read, {}, {}, diagnostics);
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(std::get<std::string>(observed), "from old closure");

    auto probed = ir::VM::callFunctionRef(probe, {}, {}, diagnostics);
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(std::get<std::string>(probed), "from old closure");
}

TEST(UiStateTest, SubscriptionsSurviveObservableReuse) {
    auto globals = std::make_shared<GlobalsTable>();

    run(globals,
        "let source = new ObservableString(\"a\", true); "
        "let output = new ObservableString(\"none\", true); "
        "source.subscribe(func (text: string) -> void { output.setData(text); });");

    run(globals,
        "let source = new ObservableString(\"b\", true); "
        "let output = new ObservableString(\"reset\", true); "
        "let setter = func (text: string) -> void { source.setData(text); };");

    auto setter = std::get<FunctionRefPtr>(globals->at("setter"));
    DiagnosticEngine diagnostics;
    [[maybe_unused]] auto result = ir::VM::callFunctionRef(setter, { std::string("notified") }, {}, diagnostics);
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(observableText(globals, "output"), "notified");
}
