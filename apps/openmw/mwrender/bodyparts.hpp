#ifndef OPENMW_MWRENDER_BODYPARTS_H
#define OPENMW_MWRENDER_BODYPARTS_H

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <osg/Vec3f>

#include "../mwmechanics/blow.hpp"

namespace osg
{
    class Node;
}

namespace MWRender
{
    struct BodyJoint
    {
        std::string mName;
        const osg::Node* mNode;
        osg::Vec3f mPosition;
        std::optional<std::size_t> mParent; // comes before this one
        float mGirth = 0.f; // from the bone to the skin
    };

    /// The joints of a skeleton, where the game last drew them. People and most creatures are built on a biped, whose
    /// names tell a thigh from a hand. The others have bones of their own names, and flesh by their length.
    std::vector<BodyJoint> findBodyJoints(std::span<const std::pair<std::string_view, const osg::Node*>> nodes);

    /// The flesh round the bones between them.
    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes);
}

#endif
