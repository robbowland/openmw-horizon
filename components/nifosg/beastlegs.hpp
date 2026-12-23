#ifndef OPENMW_COMPONENTS_NIFOSG_BEASTLEGS_HPP
#define OPENMW_COMPONENTS_NIFOSG_BEASTLEGS_HPP

#include <memory>

namespace SceneUtil
{
    struct KeyframeHolder;
}

namespace NifOsg
{
    /// Whether a clip that a Khajiit or an Argonian plays was posed on a person: it moves the feet and has no toes, and
    /// every beast clip moves its toes.
    bool isPosedOnPerson(const SceneUtil::KeyframeHolder& clip);

    /// A person's clip on a beast's legs.
    ///
    /// The two skeletons share every bone name, but "Foot" is another joint: a person's ankle, 7 units over the sole,
    /// and a beast's hock, 17 units up with the toes hanging from it. A person's clip played as it is lays the hock on
    /// the ground and the shin with it. Here the toes stand where the ball of the person's foot does, the hock rises
    /// over them as in the beast's own idle, and the knee bends the way the person's did. The body, arms and timing
    /// stay.
    ///
    /// @param person The person's own skeleton's clips, with the group "idle".
    /// @param beast The beast's.
    std::shared_ptr<const SceneUtil::KeyframeHolder> putOnBeast(const SceneUtil::KeyframeHolder& clip,
        const SceneUtil::KeyframeHolder& person, const SceneUtil::KeyframeHolder& beast);
}

#endif
