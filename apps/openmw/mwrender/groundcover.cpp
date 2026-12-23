#include "groundcover.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <span>
#include <unordered_map>
#include <vector>

#include <osg/AlphaFunc>
#include <osg/BlendFunc>
#include <osg/ComputeBoundsVisitor>
#include <osg/Geometry>
#include <osg/Program>
#include <osg/TriangleIndexFunctor>
#include <osgUtil/CullVisitor>

#include <components/debug/debuglog.hpp>
#include <components/esm3/esmreader.hpp>
#include <components/esm3/loadland.hpp>
#include <components/esm3/readerscache.hpp>
#include <components/misc/convert.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/optimizer.hpp>
#include <components/sceneutil/perinstanceattributes.hpp>
#include <components/sceneutil/templateref.hpp>
#include <components/settings/values.hpp>
#include <components/shader/shadermanager.hpp>
#include <components/terrain/quadtreenode.hpp>
#include <components/vfs/manager.hpp>
#include <components/terrain/storage.hpp>

#include "../mwworld/groundcoverstore.hpp"

#include "renderbin.hpp"
#include "vismask.hpp"

namespace MWRender
{
    namespace
    {
        using value_type = osgUtil::CullVisitor::value_type;

        // From OSG's CullVisitor.cpp
        inline value_type distance(const osg::Vec3& coord, const osg::Matrix& matrix)
        {
            return -((value_type)coord[0] * (value_type)matrix(0, 2) + (value_type)coord[1] * (value_type)matrix(1, 2)
                + (value_type)coord[2] * (value_type)matrix(2, 2) + matrix(3, 2));
        }

        inline osg::Matrix computeInstanceMatrix(
            const Groundcover::GroundcoverEntry& entry, const osg::Vec3& chunkPosition)
        {
            return osg::Matrix::scale(entry.mScale, entry.mScale, entry.mScale)
                * osg::Matrix(Misc::Convert::makeOsgQuat(entry.mPos))
                * osg::Matrix::translate(entry.mPos.asVec3() - chunkPosition);
        }

        class InstancedComputeNearFarCullCallback : public osg::DrawableCullCallback
        {
        public:
            explicit InstancedComputeNearFarCullCallback(std::span<const Groundcover::GroundcoverEntry> instances,
                const osg::Vec3& chunkPosition, const osg::BoundingBox& instanceBounds)
                : mInstanceMatrices()
                , mInstanceBounds(instanceBounds)
            {
                mInstanceMatrices.reserve(instances.size());
                for (const Groundcover::GroundcoverEntry& instance : instances)
                    mInstanceMatrices.emplace_back(computeInstanceMatrix(instance, chunkPosition));
            }

            bool cull(osg::NodeVisitor* nv, osg::Drawable* drawable, osg::RenderInfo* renderInfo) const override
            {
                osgUtil::CullVisitor& cullVisitor = *nv->asCullVisitor();
                osg::CullSettings::ComputeNearFarMode cnfMode = cullVisitor.getComputeNearFarMode();
                const osg::BoundingBox& boundingBox = drawable->getBoundingBox();
                osg::RefMatrix& matrix = *cullVisitor.getModelViewMatrix();

                if (cnfMode != osg::CullSettings::COMPUTE_NEAR_FAR_USING_PRIMITIVES
                    && cnfMode != osg::CullSettings::COMPUTE_NEAR_USING_PRIMITIVES)
                    return false;

                if (drawable->isCullingActive() && cullVisitor.isCulled(boundingBox))
                    return true;

                osg::Vec3 lookVector = cullVisitor.getLookVectorLocal();
                unsigned int bbCornerFar
                    = (lookVector.x() >= 0 ? 1 : 0) | (lookVector.y() >= 0 ? 2 : 0) | (lookVector.z() >= 0 ? 4 : 0);
                unsigned int bbCornerNear = (~bbCornerFar) & 7;
                value_type dNear = distance(boundingBox.corner(bbCornerNear), matrix);
                value_type dFar = distance(boundingBox.corner(bbCornerFar), matrix);

                if (dNear > dFar)
                    std::swap(dNear, dFar);

                if (dFar < 0)
                    return true;

                value_type computedZNear = cullVisitor.getCalculatedNearPlane();
                value_type computedZFar = cullVisitor.getCalculatedFarPlane();

                if (dNear < computedZNear || dFar > computedZFar)
                {
                    osg::Polytope frustum;
                    osg::Polytope::ClippingMask resultMask
                        = cullVisitor.getCurrentCullingSet().getFrustum().getResultMask();
                    if (resultMask)
                    {
                        // Other objects are likely cheaper and should let us skip all but a few groundcover instances
                        cullVisitor.computeNearPlane();
                        computedZNear = cullVisitor.getCalculatedNearPlane();
                        computedZFar = cullVisitor.getCalculatedFarPlane();

                        if (dNear < computedZNear)
                        {
                            dNear = computedZNear;
                            for (const auto& instanceMatrix : mInstanceMatrices)
                            {
                                osg::Matrix fullMatrix = instanceMatrix * matrix;
                                osg::Vec3d instanceLookVector(-fullMatrix(0, 2), -fullMatrix(1, 2), -fullMatrix(2, 2));
                                unsigned int instanceBbCornerFar = (instanceLookVector.x() >= 0 ? 1 : 0)
                                    | (instanceLookVector.y() >= 0 ? 2 : 0) | (instanceLookVector.z() >= 0 ? 4 : 0);
                                unsigned int instanceBbCornerNear = (~instanceBbCornerFar) & 7;
                                value_type instanceDNear
                                    = distance(mInstanceBounds.corner(instanceBbCornerNear), fullMatrix);
                                value_type instanceDFar
                                    = distance(mInstanceBounds.corner(instanceBbCornerFar), fullMatrix);

                                if (instanceDNear > instanceDFar)
                                    std::swap(instanceDNear, instanceDFar);

                                if (instanceDFar < 0 || instanceDNear > dNear)
                                    continue;

                                frustum.setAndTransformProvidingInverse(
                                    cullVisitor.getProjectionCullingStack().back().getFrustum(), fullMatrix);
                                osg::Polytope::PlaneList planes;
                                osg::Polytope::ClippingMask selectorMask = 0x1;
                                for (const auto& plane : frustum.getPlaneList())
                                {
                                    if (resultMask & selectorMask)
                                        planes.push_back(plane);
                                    selectorMask <<= 1;
                                }

                                value_type newNear
                                    = cullVisitor.computeNearestPointInFrustum(fullMatrix, planes, *drawable);
                                dNear = std::min(dNear, newNear);
                            }
                            if (dNear < computedZNear)
                                cullVisitor.setCalculatedNearPlane(dNear);
                        }

                        if (cnfMode == osg::CullSettings::COMPUTE_NEAR_FAR_USING_PRIMITIVES && dFar > computedZFar)
                        {
                            dFar = computedZFar;
                            for (const auto& instanceMatrix : mInstanceMatrices)
                            {
                                osg::Matrix fullMatrix = instanceMatrix * matrix;
                                osg::Vec3d instanceLookVector(-fullMatrix(0, 2), -fullMatrix(1, 2), -fullMatrix(2, 2));
                                unsigned int instanceBbCornerFar = (instanceLookVector.x() >= 0 ? 1 : 0)
                                    | (instanceLookVector.y() >= 0 ? 2 : 0) | (instanceLookVector.z() >= 0 ? 4 : 0);
                                unsigned int instanceBbCornerNear = (~instanceBbCornerFar) & 7;
                                value_type instanceDNear
                                    = distance(mInstanceBounds.corner(instanceBbCornerNear), fullMatrix);
                                value_type instanceDFar
                                    = distance(mInstanceBounds.corner(instanceBbCornerFar), fullMatrix);

                                if (instanceDNear > instanceDFar)
                                    std::swap(instanceDNear, instanceDFar);

                                if (instanceDFar < 0 || instanceDFar < dFar)
                                    continue;

                                frustum.setAndTransformProvidingInverse(
                                    cullVisitor.getProjectionCullingStack().back().getFrustum(), fullMatrix);
                                osg::Polytope::PlaneList planes;
                                osg::Polytope::ClippingMask selectorMask = 0x1;
                                for (const auto& plane : frustum.getPlaneList())
                                {
                                    if (resultMask & selectorMask)
                                        planes.push_back(plane);
                                    selectorMask <<= 1;
                                }

                                value_type newFar = cullVisitor.computeFurthestPointInFrustum(
                                    instanceMatrix * matrix, planes, *drawable);
                                dFar = std::max(dFar, newFar);
                            }
                            if (dFar > computedZFar)
                                cullVisitor.setCalculatedFarPlane(dFar);
                        }
                    }
                }

                return false;
            }

        private:
            std::vector<osg::Matrix> mInstanceMatrices;
            osg::BoundingBox mInstanceBounds;
        };

        class InstancingVisitor : public osg::NodeVisitor
        {
        public:
            explicit InstancingVisitor(std::span<const Groundcover::GroundcoverEntry> instances,
                osg::Vec3f& chunkPosition, const osg::Vec2f& shape)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , mInstances(instances)
                , mChunkPosition(chunkPosition)
                , mShape(shape)
            {
            }

            void apply(osg::Group& group) override
            {
                for (unsigned int i = 0; i < group.getNumChildren();)
                {
                    if (group.getChild(i)->asDrawable() && !group.getChild(i)->asGeometry())
                        group.removeChild(i);
                    else
                        ++i;
                }
                traverse(group);
            }

            void apply(osg::Geometry& geom) override
            {
                for (unsigned int i = 0; i < geom.getNumPrimitiveSets(); ++i)
                {
                    geom.getPrimitiveSet(i)->setNumInstances(static_cast<int>(mInstances.size()));
                }

                osg::ref_ptr<osg::Vec4Array> transforms = new osg::Vec4Array(static_cast<unsigned>(mInstances.size()));
                osg::BoundingBox box;
                osg::BoundingBox originalBox = geom.getBoundingBox();
                float radius = originalBox.radius();
                for (unsigned int i = 0; i < transforms->getNumElements(); i++)
                {
                    osg::Vec3f pos(mInstances[i].mPos.asVec3());
                    osg::Vec3f relativePos = pos - mChunkPosition;
                    (*transforms)[i] = osg::Vec4f(relativePos, mInstances[i].mScale);

                    // Use an additional margin due to groundcover animation
                    float instanceRadius = radius * mInstances[i].mScale * 1.1f;
                    osg::BoundingSphere instanceBounds(relativePos, instanceRadius);
                    box.expandBy(instanceBounds);
                }

                geom.setInitialBound(box);

                osg::ref_ptr<osg::Vec3Array> rotations = new osg::Vec3Array(static_cast<unsigned>(mInstances.size()));
                for (unsigned int i = 0; i < rotations->getNumElements(); i++)
                {
                    (*rotations)[i] = mInstances[i].mPos.asRotationVec3();
                }

                // Display lists do not support instancing in OSG 3.4
                geom.setUseDisplayList(false);
                geom.setUseVertexBufferObjects(true);

                geom.setVertexAttribArray(6, transforms.get(), osg::Array::BIND_PER_VERTEX);
                geom.setVertexAttribArray(7, rotations.get(), osg::Array::BIND_PER_VERTEX);
                // local (horizon137): the model's shape for the wind, the same for every instance
                osg::ref_ptr<osg::Vec2Array> shapes = new osg::Vec2Array(static_cast<unsigned>(mInstances.size()));
                std::fill(shapes->begin(), shapes->end(), mShape);
                geom.setVertexAttribArray(1, shapes.get(), osg::Array::BIND_PER_VERTEX);
                geom.setDrawCallback(new SceneUtil::PerInstanceAttributesDrawCallback({ 1, 6, 7 }));

                geom.addCullCallback(new InstancedComputeNearFarCullCallback(mInstances, mChunkPosition, originalBox));
            }

        private:
            std::span<const Groundcover::GroundcoverEntry> mInstances;
            osg::Vec3f mChunkPosition;
            osg::Vec2f mShape;
        };

        /// The bounds of merged cards: each turns to the camera about its own place.
        struct CardBounds : public osg::Drawable::ComputeBoundingBoxCallback
        {
            osg::BoundingBox computeBound(const osg::Drawable& drawable) const override
            {
                const osg::Geometry& cards = *drawable.asGeometry();
                const auto& vertices = static_cast<const osg::Vec3Array&>(*cards.getVertexArray());
                const auto& offsets = static_cast<const osg::Vec4Array&>(*cards.getVertexAttribArray(6));
                osg::BoundingBox box;
                for (std::size_t i = 0; i < vertices.size(); ++i)
                    box.expandBy(osg::BoundingSphere(osg::Vec3f(offsets[i].x(), offsets[i].y(), offsets[i].z()),
                        vertices[i].length() * offsets[i].w()));
                return box;
            }
        };

        /// Makes an array hold its elements this many times over.
        void repeat(osg::Array& array, std::size_t times)
        {
            const std::size_t size = array.getTotalDataSize();
            array.resizeArray(static_cast<unsigned int>(array.getNumElements() * times));
            char* const data = static_cast<char*>(const_cast<void*>(array.getDataPointer()));
            for (std::size_t i = 1; i < times; ++i)
                std::memcpy(data + i * size, data, size);
        }

        /// Turns a chunk's copy of a model, a card without transforms, into a mesh of cards at all the places it grows
        /// at, and adds that to the chunk. The shader reads the place from each vertex instead of from an instance, so
        /// that all cards of a chunk with the same state can become one mesh: a card has only four vertices, and a
        /// chunk many kinds of plants.
        class PlaceCards : public osg::NodeVisitor
        {
        public:
            PlaceCards(std::span<const Groundcover::GroundcoverEntry> places, const osg::Vec3f& chunkPosition,
                osg::Group& chunk)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , mPlaces(places)
                , mChunkPosition(chunkPosition)
                , mChunk(chunk)
            {
            }

            void apply(osg::Geometry& card) override
            {
                const osg::ref_ptr<osg::StateSet> state = new osg::StateSet;
                for (const osg::Node* node : getNodePath())
                    if (node->getStateSet() != nullptr)
                        state->merge(*node->getStateSet());
                card.setStateSet(state);

                const unsigned int cardVertices = card.getVertexArray()->getNumElements();
                osg::TriangleIndexFunctor<AddTriangle> triangles;
                card.accept(triangles);
                const osg::ref_ptr<osg::DrawElementsUInt> indices = new osg::DrawElementsUInt(GL_TRIANGLES);
                indices->reserve(triangles.mIndices.size() * mPlaces.size());
                const osg::ref_ptr<osg::Vec4Array> offsets = new osg::Vec4Array(osg::Array::BIND_PER_VERTEX);
                offsets->reserve(cardVertices * mPlaces.size());
                for (const Groundcover::GroundcoverEntry& place : mPlaces)
                {
                    for (const unsigned int index : triangles.mIndices)
                        indices->push_back(static_cast<unsigned int>(offsets->size()) + index);
                    offsets->insert(
                        offsets->end(), cardVertices, osg::Vec4f(place.mPos.asVec3() - mChunkPosition, place.mScale));
                }

                osg::Geometry::ArrayList arrays;
                card.getArrayList(arrays);
                for (const osg::ref_ptr<osg::Array>& array : arrays)
                    repeat(*array, mPlaces.size());
                card.setVertexAttribArray(6, offsets);
                card.setPrimitiveSetList({ indices });
                card.setComputeBoundingBoxCallback(new CardBounds);
                // Compiling marks a model with user data, and the optimizer leaves meshes with user data alone.
                card.setUserDataContainer(nullptr);
                mChunk.addChild(&card);
            }

        private:
            struct AddTriangle
            {
                std::vector<unsigned int> mIndices;

                void operator()(unsigned int a, unsigned int b, unsigned int c)
                {
                    mIndices.insert(mIndices.end(), { a, b, c });
                }
            };

            std::span<const Groundcover::GroundcoverEntry> mPlaces;
            osg::Vec3f mChunkPosition;
            osg::Group& mChunk;
        };

        class DensityCalculator
        {
        public:
            DensityCalculator(float density)
                : mDensity(density)
            {
            }

            bool isInstanceEnabled()
            {
                if (mDensity >= 1.f)
                    return true;

                mCurrentGroundcover += mDensity;
                if (mCurrentGroundcover < 1.f)
                    return false;

                mCurrentGroundcover -= 1.f;

                return true;
            }
            void reset() { mCurrentGroundcover = 0.f; }

        private:
            float mCurrentGroundcover = 0.f;
            float mDensity = 0.f;
        };

        class ViewDistanceCallback : public SceneUtil::NodeCallback<ViewDistanceCallback>
        {
        public:
            ViewDistanceCallback(float dist, const osg::BoundingBox& box)
                : mViewDistance(dist)
                , mBox(box)
            {
            }
            void operator()(osg::Node* node, osg::NodeVisitor* nv)
            {
                if (Terrain::distance(mBox, nv->getEyePoint()) <= mViewDistance)
                    traverse(node, nv);
            }

        private:
            float mViewDistance;
            osg::BoundingBox mBox;
        };

        // A fixed pseudo-random subset per reference, so that chunks of different sizes thin the same instances.
        bool isKept(const ESM::RefNum& refNum, float keep)
        {
            std::uint32_t hash = refNum.mIndex * 2654435761u ^ static_cast<std::uint32_t>(refNum.mContentFile) * 40503u;
            hash ^= hash >> 15;
            hash *= 2246822519u;
            hash ^= hash >> 13;
            return static_cast<float>(hash & 0xffffffu) < keep * static_cast<float>(0x1000000);
        }

        // A fixed value in [0, 1) per reference and salt, so a chunk rebuilt at another size places the same copies.
        float hash01(const ESM::RefNum& refNum, std::uint32_t salt)
        {
            std::uint32_t hash = refNum.mIndex * 2654435761u ^ static_cast<std::uint32_t>(refNum.mContentFile) * 40503u
                ^ salt * 3266489917u;
            hash ^= hash >> 15;
            hash *= 2246822519u;
            hash ^= hash >> 13;
            hash *= 3266489917u;
            hash ^= hash >> 16;
            return static_cast<float>(hash & 0xffffffu) / static_cast<float>(0x1000000);
        }

        // A cell's clumps by 128-unit square, for the neighbours of near copies
        class PointGrid
        {
        public:
            void add(const osg::Vec2f& point) { mSquares[key(square(point.x()), square(point.y()))].push_back(point); }

            // Distance from `from` to its nearest other point within `reach`, else `reach`
            float nearest(const osg::Vec2f& from, float reach) const
            {
                float best = reach;
                forEachWithin(from, reach, [&](const osg::Vec2f& point) {
                    if (point != from)
                        best = std::min(best, (point - from).length());
                });
                return best;
            }

            // Points within `radius` of `at`, but `exclude`
            int countWithin(const osg::Vec2f& at, float radius, const osg::Vec2f& exclude) const
            {
                int count = 0;
                forEachWithin(at, radius, [&](const osg::Vec2f& point) {
                    if (point != exclude && (point - at).length2() <= radius * radius)
                        ++count;
                });
                return count;
            }

        private:
            static constexpr float sSquareSize = 128.f;

            static int square(float coordinate) { return static_cast<int>(std::floor(coordinate / sSquareSize)); }
            static std::int64_t key(int x, int y)
            {
                return (static_cast<std::int64_t>(x) << 32) ^ static_cast<std::uint32_t>(y);
            }

            template <class F>
            void forEachWithin(const osg::Vec2f& at, float radius, F&& f) const
            {
                for (int x = square(at.x() - radius); x <= square(at.x() + radius); ++x)
                    for (int y = square(at.y() - radius); y <= square(at.y() + radius); ++y)
                    {
                        const auto it = mSquares.find(key(x, y));
                        if (it != mSquares.end())
                            for (const osg::Vec2f& point : it->second)
                                f(point);
                    }
            }

            std::unordered_map<std::int64_t, std::vector<osg::Vec2f>> mSquares;
        };

        // Near copies of a placed clump. Each goes at a fixed pseudo-random bearing, 35-50% of the way to the
        // clump's nearest neighbour, and only where at least two other clumps are near it (inside the grass, not
        // out over a road or a clearing); it keeps the source's height above the ground, with its own yaw and a
        // slightly smaller scale.
        std::size_t addNearCopies(std::vector<Groundcover::GroundcoverEntry>& entries, const ESM::RefNum& refNum,
            const ESM::CellRef& source, float scale, const PointGrid& grid, float extraCopies,
            const osg::Vec2f& cellMin, Terrain::Storage& terrain)
        {
            constexpr float reach = 400.f;
            const osg::Vec3f sourcePos = source.mPos.asVec3();
            const osg::Vec2f from(sourcePos.x(), sourcePos.y());
            const float spacing = grid.nearest(from, reach);
            if (spacing >= reach)
                return 0;
            const float whole = std::floor(extraCopies);
            const int count = static_cast<int>(whole) + (hash01(refNum, 1) < extraCopies - whole ? 1 : 0);
            // The neighbours beyond the cell are not read: near its edge one is enough
            const float margin = spacing * 1.5f;
            const float cellSize = static_cast<float>(ESM::Land::REAL_SIZE);
            float sourceGround = 0.f;
            bool haveSourceGround = false;
            std::size_t added = 0;
            for (int copy = 0; copy < count; ++copy)
            {
                for (std::uint32_t attempt = 0; attempt < 3; ++attempt)
                {
                    const std::uint32_t salt = (static_cast<std::uint32_t>(copy) * 3 + attempt + 1) * 8;
                    const float bearing = hash01(refNum, salt) * 2.f * std::numbers::pi_v<float>;
                    const float distance = spacing * (0.35f + 0.15f * hash01(refNum, salt + 1));
                    const osg::Vec2f at = from + osg::Vec2f(std::cos(bearing), std::sin(bearing)) * distance;
                    const bool atEdge = at.x() - cellMin.x() < margin || at.y() - cellMin.y() < margin
                        || cellMin.x() + cellSize - at.x() < margin || cellMin.y() + cellSize - at.y() < margin;
                    if (grid.countWithin(at, margin, from) < (atEdge ? 1 : 2))
                        continue;
                    if (!haveSourceGround)
                    {
                        sourceGround = terrain.getHeightAt(sourcePos, ESM::Cell::sDefaultWorldspaceId);
                        haveSourceGround = true;
                    }
                    const float ground
                        = terrain.getHeightAt(osg::Vec3f(at.x(), at.y(), 0.f), ESM::Cell::sDefaultWorldspaceId);
                    if (ground < 0.f && sourceGround >= 0.f)
                        continue;
                    ESM::Position pos = source.mPos;
                    pos.pos[0] = at.x();
                    pos.pos[1] = at.y();
                    pos.pos[2] = sourcePos.z() + ground - sourceGround;
                    pos.rot[2] = hash01(refNum, salt + 2) * 2.f * std::numbers::pi_v<float>;
                    entries.emplace_back(pos, scale * (0.8f + 0.25f * hash01(refNum, salt + 3)));
                    ++added;
                    break;
                }
            }
            return added;
        }

        inline bool isInChunkBorders(ESM::CellRef& ref, osg::Vec2f& minBound, osg::Vec2f& maxBound)
        {
            osg::Vec2f size = maxBound - minBound;
            if (size.x() >= 1 && size.y() >= 1)
                return true;

            osg::Vec3f pos = ref.mPos.asVec3();
            osg::Vec3f cellPos = pos / ESM::Land::REAL_SIZE;
            if ((minBound.x() > std::floor(minBound.x()) && cellPos.x() < minBound.x())
                || (minBound.y() > std::floor(minBound.y()) && cellPos.y() < minBound.y())
                || (maxBound.x() < std::ceil(maxBound.x()) && cellPos.x() >= maxBound.x())
                || (maxBound.y() < std::ceil(maxBound.y()) && cellPos.y() >= maxBound.y()))
                return false;

            return true;
        }
    }

    osg::ref_ptr<osg::Node> Groundcover::getChunk(float size, const osg::Vec2f& center, unsigned char lod,
        unsigned int lodFlags, bool activeGrid, const osg::Vec3f& viewPoint, bool compile)
    {
        if (lod > getMaxLodLevel())
            return nullptr;
        // Far cards (local): leave out chunks lying wholly inside the grass's fade start, with a chunk's width to
        // spare for the player's movement before the terrain view rebuilds this entry. A size gate would leave the
        // far corners of quarter-cell chunks (out to about 9900 units) without grass or cards.
        if (mCards)
        {
            const float width = size * static_cast<float>(ESM::Land::REAL_SIZE);
            const osg::Vec2f centerPos = center * static_cast<float>(ESM::Land::REAL_SIZE);
            const float dx = std::abs(viewPoint.x() - centerPos.x()) + width / 2.f;
            const float dy = std::abs(viewPoint.y() - centerPos.y()) + width / 2.f;
            if (std::sqrt(dx * dx + dy * dy) + width < mCardsFrom)
                return nullptr;
        }
        GroundcoverChunkId id = std::make_tuple(center, size);
        osg::ref_ptr<osg::Object> obj = mCache->getRefFromObjectCache(id);
        if (obj)
            return static_cast<osg::Node*>(obj.get());
        else
        {
            InstanceMap instances;
            // Chunks at least half a cell wide lie about 4096 units or farther away, an eighth of a cell within 2048.
            const float extraCopies
                = mCards || size >= 0.5f ? 0.f : (mNearDensity - 1.f) * (size <= 0.125f ? 1.f : 0.5f);
            const float keep = mCards ? mCardDensity : size >= 0.5f ? mDistantDensity : 1.f;
            const std::size_t copies = collectInstances(instances, size, center, keep, extraCopies);
            if (mCards)
            {
                std::size_t count = 0;
                for (const auto& [model, entries] : instances)
                    count += entries.size();
                Log(Debug::Verbose) << "Groundcover cards chunk " << center.x() << "," << center.y() << " size " << size
                                    << ": " << count << " cards of " << instances.size() << " models";
            }
            if (extraCopies > 0.f)
            {
                std::size_t count = 0;
                for (const auto& [model, entries] : instances)
                    count += entries.size();
                Log(Debug::Verbose) << "Groundcover chunk " << center.x() << "," << center.y() << " size " << size
                                    << ": " << count - copies << " clumps, " << copies << " near copies";
            }
            osg::ref_ptr<osg::Node> node = createChunk(instances, center);
            mCache->addEntryToObjectCache(id, node.get());
            return node;
        }
    }

    Groundcover::Groundcover(Resource::SceneManager* sceneManager, float density, float distantDensity,
        float nearDensity, float viewDistance, const MWWorld::GroundcoverStore& store,
        Terrain::Storage* terrainStorage)
        : Resource::NodeResourceManager<GroundcoverChunkId>(nullptr, Settings::cells().mCacheExpiryDelay)
        , mSceneManager(sceneManager)
        , mDensity(density)
        , mDistantDensity(distantDensity)
        , mNearDensity(nearDensity)
        , mStateset(new osg::StateSet)
        , mGroundcoverStore(store)
        , mTerrainStorage(terrainStorage)
    {
        setViewDistance(viewDistance);
        // MGE uses default alpha settings for groundcover, so we can not rely on alpha properties
        // Force a unified alpha handling instead of data from meshes
        osg::ref_ptr<osg::AlphaFunc> alpha = new osg::AlphaFunc(osg::AlphaFunc::GEQUAL, 128.f / 255.f);
        mStateset->setAttributeAndModes(alpha.get(), osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        mStateset->setAttributeAndModes(new osg::BlendFunc, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
        if (Settings::terrain().mObjectBlending)
        {
            // drawn after the blended land (in the stage's own bins, as the land is), so the land never fades over
            // the grass's buried lower halves
            mStateset->setRenderBinDetails(
                RenderBin_GroundcoverAfterTerrain, "RenderBin", osg::StateSet::OVERRIDE_RENDERBIN_DETAILS);
            mStateset->setNestRenderBins(false);
        }
        else
            mStateset->setRenderBinDetails(RenderBin_AlphaTested, "RenderBin", osg::StateSet::OVERRIDE_RENDERBIN_DETAILS);

        mProgramTemplate = mSceneManager->getShaderManager().getProgramTemplate()
            ? Shader::ShaderManager::cloneProgram(mSceneManager->getShaderManager().getProgramTemplate())
            : osg::ref_ptr<osg::Program>(new osg::Program);
        mProgramTemplate->addBindAttribLocation("aOffset", 6);
        mProgramTemplate->addBindAttribLocation("aRotation", 7);
        mProgramTemplate->addBindAttribLocation("aShape", 1);
    }

    Groundcover::~Groundcover() = default;

    void Groundcover::setCards(float density, float fromDistance)
    {
        mCards = true;
        mCardDensity = density;
        mCardsFrom = fromDistance;
    }

    std::size_t Groundcover::collectInstances(
        InstanceMap& instances, float size, const osg::Vec2f& center, float keep, float extraCopies)
    {
        if (mTerrainStorage == nullptr)
            extraCopies = 0.f;
        if (mDensity <= 0.f)
            return 0;
        std::size_t copies = 0;
        // Fewer but larger clumps keep the covered area: scale by the inverse square root of the kept share.
        const float scaleUp = keep < 1.f ? std::min(1.f / std::sqrt(keep), 1.7f) : 1.f;

        osg::Vec2f minBound = (center - osg::Vec2f(size / 2.f, size / 2.f));
        osg::Vec2f maxBound = (center + osg::Vec2f(size / 2.f, size / 2.f));
        DensityCalculator calculator(mDensity);
        ESM::ReadersCache readers;
        osg::Vec2i startCell = osg::Vec2i(static_cast<int>(std::floor(center.x() - size / 2.f)),
            static_cast<int>(std::floor(center.y() - size / 2.f)));
        for (int cellX = startCell.x(); cellX < startCell.x() + size; ++cellX)
        {
            for (int cellY = startCell.y(); cellY < startCell.y() + size; ++cellY)
            {
                ESM::Cell cell;
                mGroundcoverStore.initCell(cell, cellX, cellY);
                if (cell.mContextList.empty())
                    continue;

                calculator.reset();
                std::map<ESM::RefNum, ESM::CellRef> refs;
                // Every clump of the cell, also outside this chunk: the neighbours of near copies
                std::map<ESM::RefNum, osg::Vec2f> cellPoints;
                for (size_t i = 0; i < cell.mContextList.size(); ++i)
                {
                    const std::size_t index = static_cast<std::size_t>(cell.mContextList[i].index);
                    const ESM::ReadersCache::BusyItem reader = readers.get(index);
                    cell.restore(*reader, i);
                    ESM::CellRef ref;
                    bool deleted = false;
                    while (cell.getNextRef(*reader, ref, deleted))
                    {
                        if (!deleted && refs.find(ref.mRefNum) == refs.end() && !calculator.isInstanceEnabled())
                            deleted = true;
                        if (extraCopies > 0.f)
                        {
                            if (deleted)
                                cellPoints.erase(ref.mRefNum);
                            else
                                cellPoints[ref.mRefNum] = osg::Vec2f(ref.mPos.pos[0], ref.mPos.pos[1]);
                        }
                        if (!deleted && !isInChunkBorders(ref, minBound, maxBound))
                            deleted = true;

                        if (deleted)
                        {
                            refs.erase(ref.mRefNum);
                            continue;
                        }
                        refs[ref.mRefNum] = std::move(ref);
                    }
                }

                PointGrid grid;
                for (const auto& [refNum, point] : cellPoints)
                    grid.add(point);
                const osg::Vec2f cellMin(static_cast<float>(cellX * ESM::Land::REAL_SIZE),
                    static_cast<float>(cellY * ESM::Land::REAL_SIZE));

                for (auto& [refNum, cellRef] : refs)
                {
                    if (keep < 1.f && !isKept(refNum, keep))
                        continue;
                    VFS::Path::NormalizedView model = mGroundcoverStore.getGroundcoverModel(cellRef.mRefID);
                    if (model.empty())
                        continue;
                    if (mCards)
                    {
                        // meshes/x/y.nif -> meshes/grass_far/x/y.nif, if the card builder made one
                        const std::lock_guard cardLock(mCardModelsMutex);
                        auto card = mCardModels.find(model);
                        if (card == mCardModels.end())
                        {
                            std::string_view path = model.value();
                            constexpr std::string_view meshes = "meshes/";
                            VFS::Path::Normalized cardPath;
                            if (path.starts_with(meshes))
                            {
                                VFS::Path::Normalized candidate(
                                    std::string("meshes/grass_far/").append(path.substr(meshes.size())));
                                if (mSceneManager->getVFS()->exists(candidate))
                                    cardPath = std::move(candidate);
                            }
                            card = mCardModels.emplace(VFS::Path::Normalized(model), std::move(cardPath)).first;
                        }
                        if (card->second.value().empty())
                            continue;
                        model = card->second;
                    }
                    auto it = instances.find(model);
                    if (it == instances.end())
                        it = instances.emplace_hint(it, VFS::Path::Normalized(model), std::vector<GroundcoverEntry>());
                    it->second.emplace_back(cellRef);
                    it->second.back().mScale *= scaleUp;
                    if (extraCopies > 0.f)
                        copies += addNearCopies(it->second, refNum, cellRef, cellRef.mScale, grid, extraCopies,
                            cellMin, *mTerrainStorage);
                }
            }
        }
        return copies;
    }

    osg::ref_ptr<osg::Node> Groundcover::createChunk(InstanceMap& instances, const osg::Vec2f& center)
    {
        osg::ref_ptr<osg::Group> group = new osg::Group;
        osg::Vec3f worldCenter = osg::Vec3f(center.x(), center.y(), 0) * ESM::Land::REAL_SIZE;
        for (const auto& [model, entries] : instances)
        {
            const osg::Node* temp = mSceneManager->getTemplate(model);
            osg::ref_ptr<osg::Node> node = static_cast<osg::Node*>(temp->clone(osg::CopyOp::DEEP_COPY_NODES
                | osg::CopyOp::DEEP_COPY_DRAWABLES | osg::CopyOp::DEEP_COPY_USERDATA | osg::CopyOp::DEEP_COPY_ARRAYS
                | osg::CopyOp::DEEP_COPY_PRIMITIVES));

            // Keep link to original mesh to keep it in cache
            SceneUtil::addTemplateRef(*group, temp);

            if (mCards)
            {
                PlaceCards visitor(entries, worldCenter, *group);
                node->accept(visitor);
                continue;
            }

            // local (horizon136): the model's height above its origin and its radius, for the wind (shaders sway a
            // tall, wide plant, a bush or a palm, as a woody one, not as a grass blade); measured before instancing
            // replaces the drawables' bounds
            osg::ComputeBoundsVisitor shape;
            node->accept(shape);
            const osg::BoundingBox& modelBox = shape.getBoundingBox();
            const float modelRadius = std::max(std::max(std::abs(modelBox.xMin()), std::abs(modelBox.xMax())),
                std::max(std::abs(modelBox.yMin()), std::abs(modelBox.yMax())));
            // (horizon137: an instance attribute, aShape, not a uniform on each chunk's copy of the model's state set:
            // a uniform that changed between draws made Apple's driver upload every uniform again, +3 ms a frame on
            // the draw thread in Balmora)
            InstancingVisitor visitor(
                entries, worldCenter, osg::Vec2f(std::max(modelBox.zMax(), 0.f), modelRadius));
            node->accept(visitor);
            group->addChild(node);
        }

        if (mCards)
        {
            mSceneManager->shareState(group);
            SceneUtil::Optimizer optimizer;
            optimizer.optimize(group, SceneUtil::Optimizer::MERGE_GEOMETRY);
        }

        osg::ComputeBoundsVisitor cbv;
        group->accept(cbv);
        osg::BoundingBox box = cbv.getBoundingBox();
        group->addCullCallback(new ViewDistanceCallback(getViewDistance(), box));

        group->setStateSet(mStateset);
        group->setNodeMask(Mask_Groundcover);
        if (Settings::groundcover().mPointLighting)
            group->addCullCallback(new SceneUtil::LightListCallback);
        mSceneManager->recreateShaders(group, mCards ? "groundcovercard" : "groundcover", mProgramTemplate);
        mSceneManager->shareState(group);
        group->getBound();
        return group;
    }

    unsigned int Groundcover::getNodeMask()
    {
        return Mask_Groundcover;
    }

    void Groundcover::reportStats(unsigned int frameNumber, osg::Stats* stats) const
    {
        Resource::reportStats("Groundcover Chunk", frameNumber, mCache->getStats(), *stats);
    }
}
