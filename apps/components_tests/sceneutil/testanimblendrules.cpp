#include <components/sceneutil/animblendrules.hpp>

#include <gtest/gtest.h>

namespace
{
    using SceneUtil::AnimBlendRules;

    AnimBlendRules::BlendRule makeRule(std::string from, std::string to, float duration)
    {
        return { .mFromGroup = std::move(from),
            .mFromKey = {},
            .mToGroup = std::move(to),
            .mToKey = {},
            .mDuration = duration,
            .mEasing = "linear" };
    }

    TEST(SceneUtilAnimBlendRulesTest, lastRuleOfTheOverridesWinsAndTheBaseAnswersForTheRest)
    {
        const AnimBlendRules base({ makeRule("*", "*", 1.f), makeRule("*", "jump", 2.f) });
        AnimBlendRules merged = base;
        merged.addOverrideRules(AnimBlendRules({ makeRule("*", "idle*", 3.f), makeRule("*", "idle2", 4.f) }));

        const auto duration = [](const AnimBlendRules& rules, std::string to) {
            return rules.findBlendingRule("walkforward", "start", std::move(to), "start")->mDuration;
        };
        EXPECT_EQ(duration(merged, "idle2"), 4.f);
        EXPECT_EQ(duration(merged, "idle3"), 3.f);
        EXPECT_EQ(duration(merged, "jump"), 2.f);
        EXPECT_EQ(duration(merged, "runforward"), 1.f);
        EXPECT_EQ(duration(base, "idle2"), 1.f);
    }
}
