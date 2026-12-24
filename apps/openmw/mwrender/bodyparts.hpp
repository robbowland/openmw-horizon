#ifndef OPENMW_MWRENDER_BODYPARTS_H
#define OPENMW_MWRENDER_BODYPARTS_H

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <osg/Vec3f>

#include <components/misc/strings/algorithm.hpp>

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
        std::optional<osg::Vec3f> mTip; // where its flesh ends, if it goes on beyond the joints that follow
    };

    struct Flesh
    {
        float mGirth;
        std::optional<osg::Vec3f> mTip;
    };

    /// By the bone's name and in its space. A joint that isn't in it has none.
    using BodyFlesh = std::map<std::string, Flesh, Misc::StringUtils::CiComp>;

    /// The joints of a skeleton, where the game last drew them. People and most creatures are built on a biped, whose
    /// names tell a thigh from a hand. The others have bones of their own names, and flesh by their length.
    /// @param flesh of a creature that has been measured
    std::vector<BodyJoint> findBodyJoints(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes, const BodyFlesh& flesh = {});

    /// The flesh round the bones between them.
    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes, const BodyFlesh& flesh = {});
}

#endif
