#ifndef OPENMW_MWRENDER_FACEMORPHS_H
#define OPENMW_MWRENDER_FACEMORPHS_H

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace osg
{
    class Node;
}

namespace SceneUtil
{
    class TextKeyMap;
}

namespace MWRender
{
    /// local: expressions over a head's own talk and blink, set from Lua (animation.setFaceMorph). Each role is a
    /// text-key range of the head (`talk`, `blink`) with a weight eased toward its target and added to the head's
    /// morph targets that move most in that range: heads list their targets in either order, so their keys say which
    /// is which. Each sum is clamped to 1 (NifOsg::GeomMorpherController), so the head still blinks and moves its lips.
    class FaceMorphs
    {
    public:
        /// `weight` 0-1, reached in about `seconds`; a role the head lacks waits for a head that has it
        void set(std::string_view role, float weight, float seconds);

        void update(float dt);

        /// Gives a newly loaded head's morph controllers the roles' weights
        void bind(osg::Node& head, const SceneUtil::TextKeyMap& keys);

    private:
        struct Role
        {
            std::string mName; // lower case, as the text keys
            float mTarget = 0.f;
            float mSeconds = 0.3f; // about the time to reach the target
        };

        std::size_t findRole(std::string_view name);

        std::vector<Role> mRoles;
        // each role's eased weight, read by the head's controllers; only appended to, so their channels stay valid
        std::shared_ptr<std::vector<float>> mWeights = std::make_shared<std::vector<float>>();
    };
}

#endif
