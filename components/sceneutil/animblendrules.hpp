#ifndef OPENMW_COMPONENTS_SCENEUTIL_ANIMBLENDRULES_HPP
#define OPENMW_COMPONENTS_SCENEUTIL_ANIMBLENDRULES_HPP

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <components/vfs/manager.hpp>

namespace SceneUtil
{
    class AnimBlendRules
    {
    public:
        struct BlendRule
        {
            std::string mFromGroup;
            std::string mFromKey;
            std::string mToGroup;
            std::string mToKey;
            float mDuration;
            std::string mEasing;
        };

        AnimBlendRules() = default;
        explicit AnimBlendRules(std::vector<BlendRule> rules);

        void addOverrideRules(const AnimBlendRules& overrideRules);

        std::optional<BlendRule> findBlendingRule(
            std::string fromGroup, std::string fromKey, std::string toGroup, std::string toKey) const;

        static std::shared_ptr<AnimBlendRules> fromFile(const VFS::Manager* vfs, VFS::Path::NormalizedView yamlpath);

    private:
        /// The rules of each file, the last file and its last rule taking priority. Copies share them: every animation
        /// file with rules of its own adds them to the same general ones.
        std::vector<std::shared_ptr<const std::vector<BlendRule>>> mLayers;

        inline bool fitsRuleString(const std::string_view str, const std::string_view ruleStr) const;
    };
}

#endif
