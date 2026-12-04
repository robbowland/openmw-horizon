#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_TRAVERSALLINKS_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_TRAVERSALLINKS_H

#include "offmeshconnection.hpp"

#include <vector>

struct rcCompactHeightfield;
struct rcHeightfield;
struct rcPolyMesh;

namespace DetourNavigator
{
    // An actor's reach and the deepest drop it may take, in voxels of the tile's heightfield.
    struct DropLinkLimits
    {
        // How far the navmesh keeps from walls and edges (Recast's walkableRadius).
        int mWalkableRadius = 0;
        // From the ledge down to the ground.
        int mMaxDrop = 0;
    };

    // Links the ledges of a tile's polygon mesh to walkable ground below them: one-way off-mesh connections of
    // AreaType_drop, in navmesh coordinates, landing on ground (not water), two actor widths apart where they join the
    // same places. An actor takes one by walking off the edge and falling, so each link has a clear way out from the
    // ledge and down, an actor wide.
    std::vector<OffMeshConnection> makeDropLinks(const rcPolyMesh& polyMesh, const rcCompactHeightfield& compact,
        const rcHeightfield& solid, const DropLinkLimits& limits);
}

#endif
