#ifndef OPENMW_MWRENDER_BODYPARTS_H
#define OPENMW_MWRENDER_BODYPARTS_H

#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "../mwmechanics/blow.hpp"

namespace osg
{
    class Node;
}

namespace MWRender
{
    /// The flesh round the bones of a skeleton, where the game last drew it. People and most creatures are built on a
    /// biped, whose names tell a thigh from a hand. The others have bones of their own names, and flesh by their
    /// length.
    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes);
}

#endif
