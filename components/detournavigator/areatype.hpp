#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_AREATYPE_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_AREATYPE_H

#include <Recast.h>

namespace DetourNavigator
{
    enum AreaType : unsigned char
    {
        AreaType_null = RC_NULL_AREA,
        AreaType_water,
        AreaType_door,
        AreaType_pathgrid,
        // An off-mesh connection down a ledge: the actor walks off the edge and falls (traversallinks.hpp).
        AreaType_drop,
        AreaType_ground = RC_WALKABLE_AREA,
    };

    struct AreaCosts
    {
        float mWater = 1.0f;
        float mDoor = 2.0f;
        float mPathgrid = 1.0f;
        // A drop takes 1.4 to 1.9 times as long as running its length (the walk out, then a fall of 250 to 50
        // units), so a walk round of about the same time wins.
        float mDrop = 2.0f;
        float mGround = 1.0f;
    };
}

#endif
