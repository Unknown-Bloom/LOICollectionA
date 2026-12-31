#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "LOICollectionA/frontend/ComponentExpander.h"
#include "LOICollectionA/frontend/DiagnosticEngine.h"
#include "LOICollectionA/frontend/Lexer.h"
#include "LOICollectionA/frontend/Parser.h"
#include "LOICollectionA/frontend/SemanticAnalyzer.h"

#include "LOICollectionA/frontend/ir/Compiler.h"
#include "LOICollectionA/frontend/ir/Lir.h"
#include "LOICollectionA/frontend/ir/Optimizer.h"
#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/sandbox/SandboxBudget.h"

using namespace LOICollection::frontend;

namespace frontend_stress_test {
    sandbox::SandboxBudget largeBudget() {
        sandbox::SandboxBudget budget;
        budget.maxInstructions  = 100'000'000;
        budget.maxWallTime      = std::chrono::milliseconds(30'000);
        budget.maxFrames        = 100'000;
        budget.maxObjectCount   = 1'000'000;
        budget.maxArrayElements = 1'000'000;
        budget.maxStringBytes   = 16 << 20;
        budget.maxTotalBytes    = 256 << 20;
        return budget;
    }

    std::shared_ptr<ir::Chunk> compileProgram(const std::string& source, bool optimize = true) {
        DiagnosticEngine diagnostics;

        Lexer  lexer(source, diagnostics);
        Parser parser(lexer, diagnostics);

        auto ast = parser.parse();
        if (diagnostics.hasErrors() || !ast || ast->getType() != ASTNode::Type::Program)
            return nullptr;

        if (!ComponentExpander::expand(static_cast<ProgramNode&>(*ast), diagnostics) || diagnostics.hasErrors())
            return nullptr;

        SemanticAnalyzer analyzer(diagnostics);
        analyzer.analyze(static_cast<ProgramNode&>(*ast));
        if (diagnostics.hasErrors())
            return nullptr;

        auto chunk = std::make_shared<ir::Chunk>(ir::Compiler(diagnostics).compile(*ast));
        if (diagnostics.hasErrors())
            return nullptr;

        if (optimize) {
            ir::Optimizer optimizer;
            optimizer.optimize(*chunk);
        }

        return chunk;
    }

    std::string generatedProgram(int functionCount) {
        std::string source;
        source.reserve(static_cast<std::size_t>(functionCount) * 140 + 128);

        for (int i = 0; i < functionCount; ++i) {
            const std::string index = std::to_string(i);

            source += "func bench" + index + "(a: int, b: int) -> int {\n";
            source += "    let s = a * " + std::to_string(i % 7 + 2) + " + b;\n";
            source += "    let i = 0;\n";
            source += "    while (i < 3) [\n";
            source += "        s = s + i * 2 + " + index + ";\n";
            source += "        i = i + 1;\n";
            source += "    ]\n";
            source += "    return s;\n";
            source += "}\n";
        }

        source += "bench" + std::to_string(functionCount - 1) + "(1, 2)\n";
        return source;
    }

    int generatedResult(int index) { return index % 7 + 3 * index + 10; }

    std::string manyLocalsProgram(int count) {
        std::string source  = "func many(n: int) -> int {\n";
        source             += "    let v0 = n;\n";

        for (int i = 1; i < count; ++i)
            source += "    let v" + std::to_string(i) + " = v" + std::to_string(i - 1) + " + 1;\n";

        source += "    return v" + std::to_string(count - 1) + ";\n";
        source += "}\n";
        source += "many(0)\n";
        return source;
    }

    const std::string& churnProgram() {
        static const std::string source = R"(
            func churn(n: int) -> int {
                let total = 0;
                let i = 0;
                while (i < n) [
                    let a = [i, i + 1, i + 2];
                    a[1] = a[0] + a[2];
                    let s = "v" + a[1];
                    total = total + a[1] + s.length();
                    i = i + 1;
                ]
                return total;
            }
            churn(1500)
        )";

        return source;
    }

    int churnResult(int n) {
        int total = 0;

        for (int i = 0; i < n; ++i) {
            const int middle = 2 * i + 2;
            const int text   = 1;
            int       digits = 0;
            for (int value = middle; value > 0; value /= 10)
                ++digits;
            if (middle == 0)
                digits = 1;

            total += middle + text + digits;
        }

        return total;
    }
}

TEST(FrontendStressTest, LargeProgramCompilesOptimizesAndRuns) {
    constexpr int kFunctions = 600;
    auto          chunk      = frontend_stress_test::compileProgram(frontend_stress_test::generatedProgram(kFunctions));
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_stress_test::largeBudget());

    auto result = vm.run(chunk, {});
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(ir::VM::valueToString(result), std::to_string(frontend_stress_test::generatedResult(kFunctions - 1)));
}

TEST(FrontendStressTest, ManyLocalsInOneFunctionCompileAndRun) {
    auto chunk = frontend_stress_test::compileProgram(frontend_stress_test::manyLocalsProgram(200));
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_stress_test::largeBudget());

    auto result = vm.run(chunk, {});
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(ir::VM::valueToString(result), "199");
}

TEST(VMStressTest, InfiniteLoopStopsAtInstructionLimit) {
    auto chunk = frontend_stress_test::compileProgram("while (true) [ let x = 1 + 1; ]", false);
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);

    sandbox::SandboxBudget budget = frontend_stress_test::largeBudget();
    budget.maxInstructions        = 5'000;
    vm.setBudget(budget);

    [[maybe_unused]] auto result = vm.run(chunk, {});

    ASSERT_TRUE(diagnostics.hasErrors());
    EXPECT_NE(diagnostics.getErrorMessage().find("Execution budget exhausted"), std::string::npos) << diagnostics.getErrorMessage();
}

TEST(VMStressTest, UnboundedRecursionStopsAtFrameLimit) {
    auto chunk = frontend_stress_test::compileProgram(
        "func boom(n: int) -> int { return boom(n); }\n"
        "let result = boom(1);\n",
        false
    );
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);

    sandbox::SandboxBudget budget = frontend_stress_test::largeBudget();
    budget.maxFrames              = 64;
    vm.setBudget(budget);

    [[maybe_unused]] auto result = vm.run(chunk, {});

    ASSERT_TRUE(diagnostics.hasErrors());
    EXPECT_NE(diagnostics.getErrorMessage().find("Call stack depth limit exceeded"), std::string::npos) << diagnostics.getErrorMessage();
}

TEST(VMStressTest, AllocationChurnCompletesWithinBudget) {
    auto chunk = frontend_stress_test::compileProgram(frontend_stress_test::churnProgram());
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_stress_test::largeBudget());

    auto result = vm.run(chunk, {});
    ASSERT_FALSE(diagnostics.hasErrors()) << diagnostics.getErrorMessage();
    EXPECT_EQ(ir::VM::valueToString(result), std::to_string(frontend_stress_test::churnResult(1500)));
    EXPECT_LE(vm.heap().tracked(), 6'000u);
}

TEST(VMStressTest, RepeatedRunsStayDeterministic) {
    auto chunk = frontend_stress_test::compileProgram("let limit = 150;\n"
                                                      "func work(n: int) -> int {\n"
                                                      "    let s = 0;\n"
                                                      "    let i = 0;\n"
                                                      "    while (i < n) [ s = s + i * 2 + 1; i = i + 1; ]\n"
                                                      "    return s;\n"
                                                      "}\n"
                                                      "work(limit)\n");
    ASSERT_NE(chunk, nullptr);

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_stress_test::largeBudget());

    std::string expected;
    std::size_t failures = 0;

    for (int i = 0; i < 300; ++i) {
        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors()) {
            ++failures;
            continue;
        }

        const std::string text = ir::VM::valueToString(result);
        if (i == 0)
            expected = text;
        else if (text != expected)
            ++failures;
    }

    EXPECT_EQ(failures, 0u);
    EXPECT_FALSE(expected.empty());
}
