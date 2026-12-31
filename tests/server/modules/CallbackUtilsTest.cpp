#include <gtest/gtest.h>

#include <atomic>
#include <string>

#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include "common/TestSupport.h"

#include "LOICollectionA/include/CallbackUtils.h"

using namespace LOICollection::frontend;
using namespace LOICollection::LOICollectionAPI;

TEST(CallbackUtilsTest, RegisterAngGetVariable) {
    CallbackUtils::getInstance().registerVariable("test_var_one", []() -> std::string {
        return "test_value_one";
    });

    CallbackUtils::getInstance().registerVariable("test_var_two", [](Player& player) -> std::string {
        return "test_value_two_" + player.getRealName();
    });

    CallbackUtils::getInstance().registerVariable("test_var_three", [](const CallbackTypeValues& args) -> std::string {
        return "test_value_three_" + std::to_string(std::get<int>(args[0]));
    }, { ParamType::INT });

    CallbackUtils::getInstance().registerVariable("test_var_four", [](Player& player, const CallbackTypeValues& args) -> std::string {
        return "test_value_four_" + player.getRealName() + "_" + std::to_string(std::get<int>(args[0]));
    }, { ParamType::INT });

    auto player = ll::service::getLevel()->getPlayer("test_player");
    EXPECT_TRUE(player);

    auto r1 = CallbackUtils::getInstance().getValueForVariable("test_var_one");
    EXPECT_TRUE(r1.has_value());
    EXPECT_EQ(std::get<std::string>(r1.value()), "test_value_one");

    auto r2 = CallbackUtils::getInstance().getValueForVariable("test_var_two", *player);
    EXPECT_TRUE(r2.has_value());
    EXPECT_EQ(std::get<std::string>(r2.value()), "test_value_two_test_player");

    auto r3 = CallbackUtils::getInstance().getValueForVariable("test_var_three", { 10 });
    EXPECT_TRUE(r3.has_value());
    EXPECT_EQ(std::get<std::string>(r3.value()), "test_value_three_10");

    auto r4 = CallbackUtils::getInstance().getValueForVariable("test_var_four", *player, { 20 });
    EXPECT_TRUE(r4.has_value());
    EXPECT_EQ(std::get<std::string>(r4.value()), "test_value_four_test_player_20");
}

TEST(CallbackUtilsTest, TranslateString) {
    auto player = ll::service::getLevel()->getPlayer("test_player");
    EXPECT_TRUE(player);

    EXPECT_EQ(CallbackUtils::getInstance().translate("'Test ' + {test_var_one}"), "Test test_value_one");
    EXPECT_EQ(CallbackUtils::getInstance().translate("'Test ' + {test_var_two}", *player), "Test test_value_two_test_player");
    EXPECT_EQ(CallbackUtils::getInstance().translate("'Test ' + {test_var_one} + ' ' + {test_var_two}", *player), "Test test_value_one test_value_two_test_player");

    EXPECT_EQ(CallbackUtils::getInstance().translate("'Hello ' + {player_realname}", *player), "Hello test_player");
}

TEST(CallbackUtilsTest, ConcurrentRegistrationAndLookupStayConsistent) {
    auto& utils = CallbackUtils::getInstance();

    utils.registerVariable("conc_shared_var", []() -> std::string {
        return "shared";
    });

    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(6, [&](std::size_t thread) {
        if (thread < 2) {
            for (int i = 0; i < 200; ++i) {
                std::string name = "conc_var_" + std::to_string(thread) + "_" + std::to_string(i);
                utils.registerVariable(name, [i]() -> std::string {
                    return std::to_string(i);
                });
            }
            return;
        }

        for (int i = 0; i < 300; ++i) {
            auto shared = utils.getValueForVariable("conc_shared_var");
            if (!shared.has_value() || std::get<std::string>(shared.value()) != "shared") {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            if (utils.translate("'V:' + {conc_shared_var}") != "V:shared")
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    for (int thread = 0; thread < 2; ++thread) {
        for (int i = 0; i < 200; ++i) {
            auto result = utils.getValueForVariable("conc_var_" + std::to_string(thread) + "_" + std::to_string(i));
            ASSERT_TRUE(result.has_value());
            EXPECT_EQ(std::get<std::string>(result.value()), std::to_string(i));
        }
    }
}
