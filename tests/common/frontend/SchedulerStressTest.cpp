#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/LOICollectionA.h"
#include "LOICollectionA/frontend/DiagnosticEngine.h"
#include "LOICollectionA/frontend/ScriptLoader.h"
#include "LOICollectionA/frontend/SemanticAnalyzer.h"
#include "LOICollectionA/frontend/ir/Compiler.h"
#include "LOICollectionA/frontend/ir/Optimizer.h"
#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/runtime/Scheduler.h"

using namespace LOICollection::frontend;
using namespace LOICollection::frontend::runtime;

namespace scheduler_stress_test {
    const std::string& standardLibraryDir() {
        static const std::string directory = [] {
            std::vector<std::filesystem::path> candidates;

            const std::filesystem::path modDir = LOICollection::A::getInstance().getSelf().getModDir();
            if (!modDir.empty()) {
                candidates.push_back(modDir / "std");
                candidates.push_back(modDir / "assets" / "common" / "std");
            }
#ifdef LOICOLLECTION_A_STD_DIR
            candidates.push_back(std::filesystem::path(LOICOLLECTION_A_STD_DIR));
#endif
            for (const char* candidate : {
                     "assets/common/std",
                     "../assets/common/std",
                     "../../assets/common/std",
                     "../../../assets/common/std",
                 }) {
                candidates.push_back(std::filesystem::path(candidate));
            }

            for (const auto& candidate : candidates) {
                if (std::filesystem::exists(candidate / "iter.lcui"))
                    return candidate.string();
            }

            throw std::runtime_error("cannot locate assets/common/std (define LOICOLLECTION_A_STD_DIR)");
        }();

        return directory;
    }

    std::string evalProc(const std::string& program) {
        std::map<std::string, std::string> files = {
            { "/main.lcui", program },
        };

        for (const char* name : { "iter", "array", "string", "math", "result", "map", "json", "proc" }) {
            std::ifstream file(std::filesystem::path(standardLibraryDir()) / (std::string(name) + ".lcui"));
            if (!file)
                throw std::runtime_error("cannot open std module: " + std::string(name));

            std::stringstream stream;
            stream << file.rdbuf();
            files["/" + std::string(name) + ".lcui"] = stream.str();
        }

        ScriptLoader::FileReader reader = [&files](const std::string& path) -> std::optional<std::string> {
            auto it = files.find(path);
            if (it == files.end())
                return std::nullopt;
            return it->second;
        };

        DiagnosticEngine diagnostics;
        auto             loaded = ScriptLoader::load("/main.lcui", "/", reader, diagnostics);
        if (!loaded)
            throw std::runtime_error(diagnostics.getErrorMessage());

        SemanticAnalyzer analyzer(diagnostics);
        analyzer.analyze(*loaded->program);
        if (diagnostics.hasErrors())
            throw std::runtime_error(diagnostics.getErrorMessage());

        ir::Compiler compiler(diagnostics);
        auto         chunk = std::make_shared<ir::Chunk>(compiler.compile(*loaded->program));
        if (diagnostics.hasErrors())
            throw std::runtime_error(diagnostics.getErrorMessage());

        ir::Optimizer optimizer;
        optimizer.optimize(*chunk);

        ir::VM vm(diagnostics);
        auto   result = vm.run(chunk, {});
        if (diagnostics.hasErrors())
            throw std::runtime_error(diagnostics.getErrorMessage());

        return ir::VM::valueToString(result);
    }
}

class SchedulerStressTest : public testing::Test {
protected:
    void SetUp() override { ProcScheduler::getInstance().reset(); }

    void TearDown() override {
        auto& scheduler = ProcScheduler::getInstance();
        scheduler.reset();
        scheduler.setConfig(ProcSchedulerConfig{});
    }
};

TEST_F(SchedulerStressTest, ManyTasksWithMailboxTrafficComplete) {
    const std::string result = scheduler_stress_test::evalProc("import \"/proc.lcui\";"
                                                               "let i = 0;"
                                                               "let last = 0;"
                                                               "while (i < 200) ["
                                                               "  last = spawn(func() {"
                                                               "    let sum = 0;"
                                                               "    let k = 0;"
                                                               "    while (k < 3) [ sum = sum + recv(); k = k + 1; ]"
                                                               "    return sum;"
                                                               "  });"
                                                               "  let j = 0;"
                                                               "  while (j < 3) [ send(last, i + j); j = j + 1; ]"
                                                               "  i = i + 1;"
                                                               "]"
                                                               "join(last)");

    EXPECT_EQ(result, "600");
    EXPECT_EQ(ProcScheduler::getInstance().taskCount(), 200u);
}

TEST_F(SchedulerStressTest, SmallSliceCompletesLongTask) {
    auto& scheduler          = ProcScheduler::getInstance();
    auto  config             = scheduler.config();
    config.sliceInstructions = 16;
    scheduler.setConfig(config);

    const std::string result = scheduler_stress_test::evalProc("import \"/proc.lcui\";"
                                                               "let worker = spawn(func() {"
                                                               "  let s = 0;"
                                                               "  let i = 0;"
                                                               "  while (i < 2000) [ s = s + i; i = i + 1; ]"
                                                               "  return s;"
                                                               "});"
                                                               "join(worker)");

    EXPECT_EQ(result, "1999000");
    EXPECT_TRUE(scheduler.isDone(1));
}

TEST_F(SchedulerStressTest, CancelStormLeavesSchedulerUsable) {
    const std::string cancelled = scheduler_stress_test::evalProc("import \"/proc.lcui\";"
                                                                  "let i = 0;"
                                                                  "let last = 0;"
                                                                  "while (i < 100) ["
                                                                  "  last = spawn(func() { while (true) [ yield(); ] return 0; });"
                                                                  "  i = i + 1;"
                                                                  "]"
                                                                  "i = 1;"
                                                                  "while (i <= 100) [ cancel(i); i = i + 1; ]"
                                                                  "join(last)");

    EXPECT_EQ(cancelled, "task cancelled");
    EXPECT_EQ(ProcScheduler::getInstance().taskCount(), 100u);

    ProcScheduler::getInstance().reset();

    const std::string recovered = scheduler_stress_test::evalProc("import \"/proc.lcui\";"
                                                                  "let id = spawn(func() { return 7; });"
                                                                  "join(id)");

    EXPECT_EQ(recovered, "7");
    EXPECT_TRUE(ProcScheduler::getInstance().isDone(1));
}
