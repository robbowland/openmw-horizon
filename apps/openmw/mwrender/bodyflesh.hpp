#ifndef OPENMW_MWRENDER_BODYFLESH_H
#define OPENMW_MWRENDER_BODYFLESH_H

#include "bodyparts.hpp"

namespace osg
{
    class Node;
}

namespace MWRender
{
    /// How thick a creature is round its joints, measured on its own model. The names of its bones don't tell: an alit
    /// walks on its arms, and its thighs are stubs without any flesh.
    BodyFlesh measureFlesh(const osg::Node& model);
}

#endif
