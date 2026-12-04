// Drop links are ported from the climb-down links of DotRecast's jump-link builder
// (src/DotRecast.Detour.Extras/Jumplink in github.com/ikpil/DotRecast, itself a port of recast4j's detour-extras
// jumplink). Ledges are the polygon edges with no neighbour (DtEdgeExtractor). Each is sampled at voxel spacing for
// ground just inside it and ground below it further out (DtEdgeSamplerFactory.InitClimbDownSampler), and the way
// between is checked against the solid heightfield as a walk out, then a fall (DtClimbTrajectory,
// DtTrajectorySampler).
//
// Altered from the original: ground comes from the tile's compact heightfield instead of a navmesh built from the
// tile, so landings in the tile's border count too; ledges are edges of ground polygons, facing away from the
// polygon's centre; the way out and down is checked along three lines an actor wide instead of keeping runs of
// samples at least an actor wide (DtJumpSegmentBuilder); and links that join the same places are spaced two actor
// widths apart, tried from each ledge's middle outwards, at most maxDropLinksPerTile of them.
//
// DotRecast: Copyright (c) 2015 Mikko Mononen memon@inside.org, Piotr Piastucki, choi ikpil ikpil@naver.com
// recast4j: Copyright (c) 2020-2021 Piotr Piastucki piotr@jtilia.org
//
// This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held
// liable for any damages arising from the use of this software.
// Permission is granted to anyone to use this software for any purpose, including commercial applications, and to
// alter it and redistribute it freely, subject to the following restrictions:
// 1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software.
//    If you use this software in a product, an acknowledgment in the product documentation would be appreciated but
//    is not required.
// 2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original
//    software.
// 3. This notice may not be removed or altered from any source distribution.

#include "traversallinks.hpp"

#include "areatype.hpp"

#include <Recast.h>

#include <osg/Vec2f>
#include <osg/Vec3f>

#include <algorithm>
#include <cmath>
#include <optional>

namespace DetourNavigator
{
    namespace
    {
        // Each link is one more polygon of its tile, and a tile holds at most 4096 ([Navigator] max polygons per
        // tile). Links two actor widths apart reach this only along some 50000 units of ledges in an 870-unit tile.
        constexpr std::size_t maxDropLinksPerTile = 256;

        // A ground polygon's edge with no neighbour. Positions are on the heightfield's grid: x and z in voxels from
        // the corner of its border, y in voxels of height.
        struct Ledge
        {
            osg::Vec3f mStart;
            osg::Vec3f mEnd;
            osg::Vec2f mAlong; // unit, in x and z
            osg::Vec2f mOutward; // unit, in x and z, away from the polygon
        };

        // Where an actor stands at a ledge and where it lands, across, on the heightfield's grid.
        struct Way
        {
            osg::Vec2f mFrom;
            osg::Vec2f mTo;
        };

        // The floors at both ends of a way, in voxels of height.
        struct Drop
        {
            int mFromY;
            int mToY;
        };

        struct Grid
        {
            const rcCompactHeightfield& mCompact;
            const rcHeightfield& mSolid;
            DropLinkLimits mLimits;
        };

        osg::Vec2f getHorizontal(const osg::Vec3f& value)
        {
            return osg::Vec2f(value.x(), value.z());
        }

        osg::Vec3f getVertex(const rcPolyMesh& polyMesh, unsigned short index)
        {
            // Vertices count from the corner of the tile, the heightfield's columns from the corner of its border.
            const unsigned short* const vertex = &polyMesh.verts[index * 3];
            return osg::Vec3f(static_cast<float>(vertex[0] + polyMesh.borderSize), static_cast<float>(vertex[1]),
                static_cast<float>(vertex[2] + polyMesh.borderSize));
        }

        std::vector<Ledge> findLedges(const rcPolyMesh& polyMesh)
        {
            std::vector<Ledge> result;
            const int nvp = polyMesh.nvp;
            for (int i = 0; i < polyMesh.npolys; ++i)
            {
                if (polyMesh.areas[i] != AreaType_ground)
                    continue;
                const unsigned short* const vertices = &polyMesh.polys[i * 2 * nvp];
                const unsigned short* const neighbours = vertices + nvp;
                int count = 0;
                osg::Vec2f centre;
                while (count < nvp && vertices[count] != RC_MESH_NULL_IDX)
                    centre += getHorizontal(getVertex(polyMesh, vertices[count++]));
                centre /= static_cast<float>(count);
                for (int j = 0; j < count; ++j)
                {
                    // A neighbour is a polygon's index, 0x8000 | side on the tile's side, or RC_MESH_NULL_IDX.
                    if (neighbours[j] != RC_MESH_NULL_IDX)
                        continue;
                    const osg::Vec3f start = getVertex(polyMesh, vertices[j]);
                    const osg::Vec3f end = getVertex(polyMesh, vertices[(j + 1) % count]);
                    osg::Vec2f along = getHorizontal(end - start);
                    along.normalize();
                    osg::Vec2f outward(along.y(), -along.x());
                    if (outward * (getHorizontal(start + end) * 0.5f - centre) < 0)
                        outward = -outward;
                    result.push_back(Ledge{ start, end, along, outward });
                }
            }
            return result;
        }

        std::optional<int> getColumn(int width, int height, const osg::Vec2f& position)
        {
            const int x = static_cast<int>(std::floor(position.x()));
            const int z = static_cast<int>(std::floor(position.y()));
            if (x < 0 || z < 0 || x >= width || z >= height)
                return std::nullopt;
            return x + z * width;
        }

        // The highest ground of a column within [minY, maxY] that the navmesh keeps: erosion leaves RC_NULL_AREA within
        // an actor's radius of walls and edges, region building leaves region 0 on islands too small to keep, and
        // water is only a surface to swim at.
        std::optional<int> findFloor(
            const rcCompactHeightfield& compact, const osg::Vec2f& position, int minY, int maxY)
        {
            const std::optional<int> column = getColumn(compact.width, compact.height, position);
            if (!column.has_value())
                return std::nullopt;
            const rcCompactCell& cell = compact.cells[*column];
            std::optional<int> result;
            for (unsigned i = cell.index, end = cell.index + cell.count; i < end; ++i) // upwards
            {
                const int y = compact.spans[i].y;
                if (minY <= y && y <= maxY && compact.areas[i] == AreaType_ground && compact.spans[i].reg != 0)
                    result = y;
            }
            return result;
        }

        // Whether solid geometry fills any of [minY, maxY] in a column; beyond the heightfield, it may.
        bool isBlocked(const rcHeightfield& solid, const osg::Vec2f& position, int minY, int maxY)
        {
            const std::optional<int> column = getColumn(solid.width, solid.height, position);
            if (!column.has_value())
                return true;
            for (const rcSpan* span = solid.spans[*column]; span != nullptr; span = span->next)
                if (static_cast<int>(span->smin) <= maxY && minY <= static_cast<int>(span->smax))
                    return true;
            return false;
        }

        // As DotRecast does, stand a fifth of a radius inside the edge and land past two radii out, where the
        // navmesh below a wall begins (each keeps a radius from the wall).
        Way getWayOff(const Ledge& ledge, const osg::Vec3f& point, float radius)
        {
            return Way{
                .mFrom = getHorizontal(point) - ledge.mOutward * (0.2f * radius),
                .mTo = getHorizontal(point) + ledge.mOutward * (2 * radius + 2),
            };
        }

        // Whether an actor can walk from a ledge out over the landing at the ledge's height, a step-high lip being no
        // obstacle, then fall to it with nothing above the landing up to the actor's head.
        bool isClear(const Grid& grid, const Way& way, const Drop& drop)
        {
            const int climb = grid.mCompact.walkableClimb;
            const int headY = drop.mFromY + grid.mCompact.walkableHeight - 1;
            const osg::Vec2f across = way.mTo - way.mFrom;
            const int steps = static_cast<int>(std::ceil(across.length()));
            for (int i = 0; i <= steps; ++i)
            {
                const osg::Vec2f position = way.mFrom + across * (static_cast<float>(i) / steps);
                if (isBlocked(grid.mSolid, position, drop.mFromY + climb + 1, headY))
                    return false;
            }
            return !isBlocked(grid.mSolid, way.mTo, drop.mToY + climb + 1, headY);
        }

        std::optional<Drop> findDrop(const Grid& grid, const Ledge& ledge, const Way& way, int edgeY)
        {
            const int climb = grid.mCompact.walkableClimb;

            const std::optional<int> fromY = findFloor(grid.mCompact, way.mFrom, edgeY - climb, edgeY + climb);
            if (!fromY.has_value())
                return std::nullopt;

            const std::optional<int> toY
                = findFloor(grid.mCompact, way.mTo, *fromY - grid.mLimits.mMaxDrop, *fromY - climb - 1);
            if (!toY.has_value())
                return std::nullopt;

            const Drop drop{ .mFromY = *fromY, .mToY = *toY };
            const osg::Vec2f side = ledge.mAlong * static_cast<float>(grid.mLimits.mWalkableRadius);
            for (const osg::Vec2f& offset : { osg::Vec2f(), side, -side })
                if (!isClear(grid, Way{ way.mFrom + offset, way.mTo + offset }, drop))
                    return std::nullopt;

            return drop;
        }

        // Whether a way joins the same places as one already linked: links on two sides of a corner start together
        // but land apart.
        bool isNearAny(const std::vector<Way>& ways, const Way& way, float distance)
        {
            const auto isNear = [&](const osg::Vec2f& lhs, const osg::Vec2f& rhs) {
                return (lhs - rhs).length2() < distance * distance;
            };
            return std::any_of(ways.begin(), ways.end(),
                [&](const Way& v) { return isNear(v.mFrom, way.mFrom) && isNear(v.mTo, way.mTo); });
        }

        // Positions along a ledge at most a voxel apart, from its middle outwards, so that a link sits in the middle
        // of a ledge rather than at a corner.
        std::vector<float> getPositionsFromMiddle(const Ledge& ledge)
        {
            const float length = getHorizontal(ledge.mEnd - ledge.mStart).length();
            const int intervals = std::max(2, static_cast<int>(std::ceil(length)));
            const int middle = intervals / 2;
            std::vector<float> result;
            result.reserve(intervals + 1);
            for (int distance = 0; distance <= intervals - middle; ++distance)
            {
                result.push_back(static_cast<float>(middle + distance) / intervals);
                if (distance > 0 && middle - distance >= 0)
                    result.push_back(static_cast<float>(middle - distance) / intervals);
            }
            return result;
        }

        osg::Vec3f toNavMeshPosition(const rcCompactHeightfield& compact, const osg::Vec2f& position, int y)
        {
            return osg::Vec3f(compact.bmin[0] + position.x() * compact.cs,
                compact.bmin[1] + static_cast<float>(y) * compact.ch, compact.bmin[2] + position.y() * compact.cs);
        }
    }

    std::vector<OffMeshConnection> makeDropLinks(const rcPolyMesh& polyMesh, const rcCompactHeightfield& compact,
        const rcHeightfield& solid, const DropLinkLimits& limits)
    {
        const Grid grid{ compact, solid, limits };
        const float radius = static_cast<float>(limits.mWalkableRadius);
        const float spacing
            = 4 * radius; // two actor widths as the navmesh keeps them from walls (190 units by default)
        std::vector<Way> linked;
        std::vector<OffMeshConnection> result;

        for (const Ledge& ledge : findLedges(polyMesh))
        {
            for (const float position : getPositionsFromMiddle(ledge))
            {
                const osg::Vec3f point = ledge.mStart + (ledge.mEnd - ledge.mStart) * position;
                const Way way = getWayOff(ledge, point, radius);
                if (isNearAny(linked, way, spacing))
                    continue;

                const std::optional<Drop> drop = findDrop(grid, ledge, way, static_cast<int>(std::round(point.y())));
                if (!drop.has_value())
                    continue;

                linked.push_back(way);
                result.push_back(OffMeshConnection{ toNavMeshPosition(compact, way.mFrom, drop->mFromY),
                    toNavMeshPosition(compact, way.mTo, drop->mToY), AreaType_drop });
                if (result.size() == maxDropLinksPerTile)
                    return result;
            }
        }

        return result;
    }
}
