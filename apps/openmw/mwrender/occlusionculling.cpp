#include "occlusionculling.hpp"

#include <algorithm>
#include <limits>

#include <osg/AlphaFunc>
#include <osg/BoundingBox>
#include <osg/BoundingSphere>
#include <osg/Camera>
#include <osg/ComputeBoundsVisitor>
#include <osg/FrontFace>
#include <osg/Geometry>
#include <osg/Group>
#include <osg/NodeVisitor>
#include <osg/PositionAttitudeTransform>
#include <osg/Transform>
#include <osgUtil/CullVisitor>
#include <osgUtil/RenderStage>

#include <components/debug/debuglog.hpp>
#include <components/misc/constants.hpp>
#include <components/sceneutil/occlusionculling.hpp>
#include <components/settings/values.hpp>
#include <components/terrain/terrainoccluder.hpp>

#include "vismask.hpp"

namespace
{
    class CollectMeshVisitor : public osg::NodeVisitor
    {
    public:
        CollectMeshVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Transform& transform) override
        {
            osg::Matrix matrix;
            if (!mMatrixStack.empty())
                matrix = mMatrixStack.back();
            transform.computeLocalToWorldMatrix(matrix, this);
            mMatrixStack.push_back(matrix);
            traverse(transform);
            mMatrixStack.pop_back();
        }

        void apply(osg::Drawable& drawable) override
        {
            auto* geom = drawable.asGeometry();
            if (!geom)
                return;

            if (!hidesWhatIsBehind(getNodePath()))
                return;

            const auto* verts = dynamic_cast<const osg::Vec3Array*>(geom->getVertexArray());
            if (!verts || verts->empty())
                return;

            osg::Matrix matrix;
            if (!mMatrixStack.empty())
                matrix = mMatrixStack.back();

            unsigned int baseVertex = static_cast<unsigned int>(mVertices.size());
            for (const auto& v : *verts)
                mVertices.push_back(v * matrix);

            for (unsigned int p = 0; p < geom->getNumPrimitiveSets(); ++p)
                collectTriangles(geom->getPrimitiveSet(p), baseVertex, verts->size());
        }

        std::vector<osg::Vec3f> mVertices;
        std::vector<unsigned int> mIndices;

    private:
        // See-through drawables, such as leaves and glass, hide nothing. Those with a clockwise front are left out
        // too: the culler takes clockwise triangles for the back.
        // The parents come from the traversal path, not node.getParents(): object paging copies only the nodes of
        // a template and shares its drawables, so while one chunk is built here, another thread copying the same
        // template adds parents to the shared drawable, and reading its parent list could crash.
        static bool hidesWhatIsBehind(const osg::NodePath& path)
        {
            return std::ranges::none_of(path, [](const osg::Node* node) {
                const osg::StateSet* const state = node->getStateSet();
                if (state == nullptr)
                    return false;
                const auto* const frontFace
                    = static_cast<const osg::FrontFace*>(state->getAttribute(osg::StateAttribute::FRONTFACE));
                return state->getAttribute(osg::StateAttribute::ALPHAFUNC) != nullptr
                    || (state->getMode(GL_BLEND) & osg::StateAttribute::ON) != 0
                    || (frontFace != nullptr && frontFace->getMode() == osg::FrontFace::CLOCKWISE);
            });
        }

        void collectTriangles(const osg::PrimitiveSet* pset, unsigned int baseVertex, std::size_t vertexCount)
        {
            const auto add = [&](unsigned int i, unsigned int j, unsigned int k) {
                const unsigned int corners[] = { pset->index(i), pset->index(j), pset->index(k) };
                // A broken file may name vertices that do not exist.
                if (std::ranges::max(corners) >= vertexCount)
                    return;
                for (const unsigned int corner : corners)
                    mIndices.push_back(baseVertex + corner);
            };
            const unsigned int count = pset->getNumIndices();
            switch (pset->getMode())
            {
                case GL_TRIANGLES:
                    for (unsigned int i = 0; i + 2 < count; i += 3)
                        add(i, i + 1, i + 2);
                    break;
                case GL_TRIANGLE_STRIP:
                    for (unsigned int i = 0; i + 2 < count; ++i)
                        add(i + i % 2, i + 1 - i % 2, i + 2);
                    break;
                case GL_TRIANGLE_FAN:
                    for (unsigned int i = 1; i + 1 < count; ++i)
                        add(0, i, i + 1);
                    break;
                default:
                    break;
            }
        }

        std::vector<osg::Matrix> mMatrixStack;
    };
}

namespace MWRender
{
    OccluderMesh buildOccluderMesh(osg::Node* node, int gridRes, float shrinkFactor)
    {
        OccluderMesh mesh;

        CollectMeshVisitor cmv;
        node->accept(cmv);

        if (cmv.mIndices.empty() || cmv.mVertices.size() < 3)
        {
            osg::ComputeBoundsVisitor cbv;
            node->accept(cbv);
            mesh.aabb = cbv.getBoundingBox();
            return mesh;
        }

        for (const auto& v : cmv.mVertices)
            mesh.aabb.expandBy(v);
        const osg::Vec3f size = mesh.aabb._max - mesh.aabb._min;
        const float detail = std::max({ size.x(), size.y(), size.z() }) / gridRes;

        // Only triangles the object is drawn with, not merged or averaged ones: those bulge past its surface in places
        // and would hide what stands against it, such as a window or a plant by the wall.
        constexpr unsigned int unused = std::numeric_limits<unsigned int>::max();
        std::vector<unsigned int> newIndices(cmv.mVertices.size(), unused);
        for (size_t i = 0; i + 2 < cmv.mIndices.size(); i += 3)
        {
            const unsigned int* const triangle = &cmv.mIndices[i];
            const osg::Vec3f& corner = cmv.mVertices[triangle[0]];
            const osg::Vec3f doubleArea = (cmv.mVertices[triangle[1]] - corner) ^ (cmv.mVertices[triangle[2]] - corner);
            if (!(doubleArea.length() >= detail * detail))
                continue;
            for (int k = 0; k < 3; ++k)
            {
                unsigned int& index = newIndices[triangle[k]];
                if (index == unused)
                {
                    index = static_cast<unsigned int>(mesh.vertices.size());
                    mesh.vertices.push_back(cmv.mVertices[triangle[k]]);
                }
                mesh.indices.push_back(index);
            }
        }

        if (!mesh.vertices.empty())
        {
            osg::Vec3f center(0, 0, 0);
            for (const auto& v : mesh.vertices)
                center += v;
            center /= static_cast<float>(mesh.vertices.size());
            for (auto& v : mesh.vertices)
                v = center + (v - center) * shrinkFactor;
        }

        return mesh;
    }

    SceneOcclusionCallback::SceneOcclusionCallback(SceneUtil::OcclusionCuller* culler,
        Terrain::TerrainOccluder* occluder, int radiusCells, bool enableTerrainOccluder, bool enableDebugOverlay,
        bool enableDebugMessages, bool enableInteriors)
        : mCuller(culler)
        , mTerrainOccluder(occluder)
        , mRadiusCells(radiusCells)
        , mEnableTerrainOccluder(enableTerrainOccluder)
        , mEnableDebugOverlay(enableDebugOverlay)
        , mEnableDebugMessages(enableDebugMessages)
        , mEnableInteriors(enableInteriors)
    {
    }

    void SceneOcclusionCallback::setCellType(bool isInterior, bool isQuasiExterior)
    {
        mIsInterior = isInterior;
        mIsQuasiExterior = isQuasiExterior;
    }

    void SceneOcclusionCallback::setupDebugOverlay()
    {
        unsigned int w, h;
        mCuller->getResolution(w, h);
        if (w == 0 || h == 0)
            return;

        mDepthPixels.resize(w * h);

        // Create image to hold depth data (luminance float -> converted to RGBA)
        mDebugImage = new osg::Image;
        mDebugImage->allocateImage(w, h, 1, GL_LUMINANCE, GL_FLOAT);

        // Create texture from image
        mDebugTexture = new osg::Texture2D(mDebugImage);
        mDebugTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::NEAREST);
        mDebugTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::NEAREST);
        mDebugTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        mDebugTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        mDebugTexture->setResizeNonPowerOfTwoHint(false);

        // Create POST_RENDER camera in corner of screen
        mDebugCamera = new osg::Camera;
        mDebugCamera->setName("OcclusionDebugCamera");
        mDebugCamera->setReferenceFrame(osg::Transform::ABSOLUTE_RF);
        mDebugCamera->setRenderOrder(osg::Camera::POST_RENDER, 100);
        mDebugCamera->setAllowEventFocus(false);
        mDebugCamera->setClearMask(0);
        mDebugCamera->setProjectionMatrix(osg::Matrix::ortho2D(0, 1, 0, 1));
        mDebugCamera->setViewMatrix(osg::Matrix::identity());
        mDebugCamera->getOrCreateStateSet()->setMode(GL_DEPTH_TEST, osg::StateAttribute::OFF);
        mDebugCamera->getOrCreateStateSet()->setMode(GL_LIGHTING, osg::StateAttribute::OFF);
        mDebugCamera->setCullingActive(false);

        // Scale viewport to show in bottom-left corner (400px wide, aspect-correct height)
        float displayWidth = 400.0f;
        float displayHeight = displayWidth * static_cast<float>(h) / static_cast<float>(w);
        mDebugCamera->setViewport(0, 0, static_cast<int>(displayWidth), static_cast<int>(displayHeight));

        // Create textured quad
        osg::ref_ptr<osg::Geometry> quad
            = osg::createTexturedQuadGeometry(osg::Vec3(0, 0, 0), osg::Vec3(1, 0, 0), osg::Vec3(0, 1, 0));
        quad->setCullingActive(false);

        osg::StateSet* ss = quad->getOrCreateStateSet();
        ss->setTextureAttributeAndModes(0, mDebugTexture, osg::StateAttribute::ON);

        mDebugCamera->addChild(quad);
    }

    void SceneOcclusionCallback::updateDebugOverlay(osgUtil::CullVisitor* cv)
    {
        if (!mDebugCamera)
            return;

        unsigned int w, h;
        mCuller->getResolution(w, h);

        // Read depth buffer from MOC
        mCuller->computePixelDepthBuffer(mDepthPixels.data());

        // Copy to image (normalize: MOC stores 1/w, so closer = larger values)
        float* imageData = reinterpret_cast<float*>(mDebugImage->data());
        for (unsigned int i = 0; i < w * h; ++i)
        {
            float d = mDepthPixels[i];
            // MOC depth is 1/w (reciprocal clip-space w). 0 = far/empty, larger = closer.
            // Clamp and invert for visualization: dark = far, bright = near
            imageData[i] = std::min(d * 50.0f, 1.0f);
        }
        mDebugImage->dirty();

        // Inject debug camera into the cull visitor so it gets rendered
        unsigned int traversalMask = cv->getTraversalMask();
        cv->setTraversalMask(0xffffffff);
        mDebugCamera->accept(*cv);
        cv->setTraversalMask(traversalMask);
    }

    void SceneOcclusionCallback::operator()(osg::Node* node, osgUtil::CullVisitor* cv)
    {
        // Only run occlusion for the main scene camera.
        // Skip shadow cameras, water reflection, and any other cameras.
        osg::Camera* cam = cv->getCurrentCamera();
        if (cam->getName() != Constants::SceneCamera)
        {
            traverse(node, cv);
            return;
        }

        // The scene is traversed multiple times per frame: once for the main cull pass,
        // and again by MWShadowTechnique::cullShadowReceivingScene (same camera name).
        // Only set up MOC on the first traversal; subsequent passes just traverse normally.
        unsigned int frameNumber = cv->getFrameStamp()->getFrameNumber();
        if (frameNumber == mLastFrameNumber)
        {
            traverse(node, cv);
            return;
        }
        mLastFrameNumber = frameNumber;

        // Skip MSOC entirely in interiors (unless enabled via setting)
        if (mIsInterior && !mEnableInteriors)
        {
            traverse(node, cv);
            return;
        }

        // Begin occlusion frame with camera matrices
        mCuller->beginFrame(cam->getViewMatrix(), cam->getProjectionMatrix());

        // Build and rasterize terrain occluder mesh (skip for quasi-exteriors and interiors — no real terrain)
        if (mEnableTerrainOccluder && !mIsQuasiExterior && !mIsInterior && mTerrainOccluder->hasTerrainData())
        {
            mPositions.clear();
            mIndices.clear();
            mTerrainOccluder->build(cv->getEyePoint(), mRadiusCells, mPositions, mIndices);

            if (!mPositions.empty())
                mCuller->rasterizeTerrainOccluder(mPositions, mIndices);
        }

        // Continue normal cull traversal — CellOcclusionCallbacks will test against the buffer
        traverse(node, cv);

        // End the occlusion frame so sub-camera traversals (water reflection/refraction,
        // shadow cameras) that share this scene graph don't incorrectly cull against
        // the main camera's occlusion buffer.
        mCuller->endFrame();

        // Update debug overlay AFTER traversal (terrain + building occluders now in buffer)
        if (mEnableDebugOverlay)
        {
            if (!mDebugCamera)
                setupDebugOverlay();
            updateDebugOverlay(cv);
        }

        if (mEnableDebugMessages)
        {
            static int frameCount = 0;
            if (++frameCount % 300 == 0)
            {
                const auto terrainTris = mIndices.size() / 3;
                const auto bldgTris = mCuller->getNumBuildingTris();
                const auto terrainVerts = mPositions.size();
                const auto bldgVerts = mCuller->getNumBuildingVerts();
                Log(Debug::Info) << "OcclusionCull: terrain tris=" << terrainTris << " terrain verts=" << terrainVerts
                                 << " bldg occluders=" << mCuller->getNumBuildingOccluders()
                                 << " bldg tris=" << bldgTris << " bldg verts=" << bldgVerts
                                 << " total tris=" << (terrainTris + bldgTris)
                                 << " total verts=" << (terrainVerts + bldgVerts)
                                 << " tested=" << mCuller->getNumTested()
                                 << " occluded=" << mCuller->getNumOccluded();
            }
        }
    }

    PagedOccluderCallback::PagedOccluderCallback(
        SceneUtil::OcclusionCuller* culler, float maxDistance, unsigned int maxTriangles)
        : mCuller(culler)
        , mMaxDistanceSq(maxDistance * maxDistance)
        , mMaxTriangles(maxTriangles)
    {
    }

    void PagedOccluderCallback::operator()(osg::Node* node, osgUtil::CullVisitor* cv)
    {
        if (!mCuller->isFrameActive())
        {
            traverse(node, cv);
            return;
        }

        // Transform chunk bounding sphere from local to world space.
        // The chunk sits under a PAT, so node->getBound() is in chunk-local space.
        const osg::BoundingSphere& bs = node->getBound();
        if (bs.valid())
        {
            osg::Matrixd viewInverse;
            viewInverse.invert(cv->getCurrentCamera()->getViewMatrix());
            const osg::Matrixd modelToWorld = *cv->getModelViewMatrix() * viewInverse;
            const osg::Vec3f worldCenter = bs.center() * modelToWorld;
            const float r = bs.radius();

            osg::BoundingBox worldBB(worldCenter.x() - r, worldCenter.y() - r, worldCenter.z() - r, worldCenter.x() + r,
                worldCenter.y() + r, worldCenter.z() + r);

            // If entire chunk is occluded, skip rasterization AND traversal
            if (!mCuller->testVisibleAABB(worldBB))
                return;

            // Rasterize nearby building occluder meshes for visible chunks
            const osg::Vec3f eyeWorld(viewInverse(3, 0), viewInverse(3, 1), viewInverse(3, 2));

            if (auto* udc = node->getUserDataContainer())
            {
                for (unsigned int i = 0; i < udc->getNumUserObjects(); ++i)
                {
                    if (auto* pod = dynamic_cast<PagedOccluderData*>(udc->getUserObject(i)))
                    {
                        for (const auto& occMesh : pod->mOccluderMeshes)
                        {
                            if (occMesh.indices.empty())
                                continue;

                            const osg::Vec3f center = occMesh.aabb.center();
                            if ((center - eyeWorld).length2() > mMaxDistanceSq)
                                continue;

                            unsigned int newTris = static_cast<unsigned int>(occMesh.indices.size() / 3);
                            if (mMaxTriangles > 0 && mCuller->getNumBuildingTris() + newTris > mMaxTriangles)
                                continue;

                            mCuller->rasterizeOccluder(occMesh.aabb, occMesh.vertices, occMesh.indices);
                        }
                        break;
                    }
                }
            }
        }

        traverse(node, cv);
    }

    CellOcclusionCallback::CellOcclusionCallback(SceneUtil::OcclusionCuller* culler, float occluderMinRadius,
        float occluderMaxRadius, float occluderShrinkFactor, int occluderMeshResolution, int occluderMaxMeshResolution,
        float occluderInsideThreshold, float occluderMaxDistance, bool enableStaticOccluders,
        unsigned int maxTriangles)
        : mCuller(culler)
        , mOccluderMinRadius(occluderMinRadius)
        , mOccluderMaxRadius(occluderMaxRadius)
        , mOccluderShrinkFactor(occluderShrinkFactor)
        , mOccluderMeshResolution(occluderMeshResolution)
        , mOccluderMaxMeshResolution(occluderMaxMeshResolution)
        , mOccluderInsideThreshold(occluderInsideThreshold)
        , mOccluderMaxDistanceSq(occluderMaxDistance * occluderMaxDistance)
        , mEnableStaticOccluders(enableStaticOccluders)
        , mMaxTriangles(maxTriangles)
        , mCullLargeObjects(Settings::camera().mOcclusionCullLargeObjects)
    {
    }

    namespace
    {
        const osg::PositionAttitudeTransform* asPat(const osg::Node* node)
        {
            const osg::Transform* transform = node->asTransform();
            return transform ? transform->asPositionAttitudeTransform() : nullptr;
        }
    }

    const OccluderMesh* CellOcclusionCallback::getOccluderMesh(osg::Node* node)
    {
        const osg::PositionAttitudeTransform* pat = asPat(node);
        auto it = mMeshCache.find(node);
        if (it != mMeshCache.end())
        {
            CachedMesh& cached = it->second;
            if (cached.mNode.get() == node)
            {
                // Meshes are world-space; an object that has moved since (e.g. an animated boat)
                // would leave its occluder behind, so it stops being an occluder altogether.
                if (!cached.mMoved && pat
                    && (pat->getPosition() != cached.mPosition || pat->getAttitude() != cached.mAttitude))
                    cached.mMoved = true;
                return cached.mMoved ? nullptr : &cached.mMesh;
            }
            mMeshCache.erase(it); // freed node, address reused by a new object
        }
        if (!mCuller->consumeMeshBuild())
            return nullptr;

        int meshRes = mOccluderMeshResolution;
        float radius = node->getBound().radius();
        if (radius > mOccluderMinRadius && mOccluderMinRadius > 0)
        {
            float scale = radius / mOccluderMinRadius;
            meshRes = std::clamp(
                static_cast<int>(mOccluderMeshResolution * scale), mOccluderMeshResolution, mOccluderMaxMeshResolution);
        }
        OccluderMesh mesh = buildOccluderMesh(node, meshRes, mOccluderShrinkFactor);

        if (mesh.indices.empty() && !mesh.aabb.valid())
        {
            Log(Debug::Verbose) << "OccMesh cached (no triangles): \"" << node->getName() << "\"";
        }
        else
        {
            Log(Debug::Verbose) << "OccMesh cached: \"" << node->getName() << "\" verts=" << mesh.vertices.size()
                                << " tris=" << (mesh.indices.size() / 3) << " sphere=" << node->getBound().radius();
        }

        CachedMesh cached;
        cached.mNode = node;
        if (pat)
        {
            cached.mPosition = pat->getPosition();
            cached.mAttitude = pat->getAttitude();
        }
        cached.mMesh = std::move(mesh);
        return &mMeshCache.insert_or_assign(node, std::move(cached)).first->second.mMesh;
    }

    void CellOcclusionCallback::rasterizeLargeOccluder(
        osg::Node* child, const OccluderMesh& mesh, osgUtil::CullVisitor* cv)
    {
        // Rasterize as occluder if in range and camera is not inside the building.
        // Test against terrain-only buffer so other buildings don't prevent rasterization
        // of adjacent buildings (which would reduce culling coverage for Pass 2).
        if (!mesh.aabb.valid() || !mEnableStaticOccluders || mesh.indices.empty()
            || !mCuller->testVisibleAABBTerrainOnly(mesh.aabb))
            return;
        const osg::BoundingSphere& bs = child->getBound();
        if ((bs.center() - cv->getEyePoint()).length2() >= mOccluderMaxDistanceSq)
            return;
        osg::Vec3f center = mesh.aabb.center();
        osg::Vec3f halfExtent
            = (osg::Vec3f(mesh.aabb.xMax(), mesh.aabb.yMax(), mesh.aabb.zMax()) - center) * mOccluderInsideThreshold;
        osg::BoundingBox scaledBB;
        scaledBB.expandBy(center - halfExtent);
        scaledBB.expandBy(center + halfExtent);
        if (scaledBB.contains(cv->getEyePoint()))
            return;
        unsigned int newTris = static_cast<unsigned int>(mesh.indices.size() / 3);
        if (mMaxTriangles == 0 || mCuller->getNumBuildingTris() + newTris <= mMaxTriangles)
        {
            mCuller->rasterizeOccluder(mesh.aabb, mesh.vertices, mesh.indices);
        }
    }

    void CellOcclusionCallback::operator()(osg::Group* node, osgUtil::CullVisitor* cv)
    {
        // If occlusion is not active this frame (interior, shadow camera, etc.), traverse normally
        if (!mCuller->isFrameActive())
        {
            traverse(node, cv);
            return;
        }

        // Test cell bounding box against terrain-only depth — if fully hidden by terrain,
        // skip entire cell. Use terrain-only so buildings in adjacent cells don't
        // false-cull entire cells that are clearly in view.
        const osg::BoundingSphere& cellBS = node->getBound();
        if (cellBS.valid())
        {
            osg::BoundingBox cellBB;
            cellBB.expandBy(cellBS);

            if (!mCuller->testVisibleAABBTerrainOnly(cellBB))
                return; // Entire cell hidden by terrain — no children traversed
        }

        const unsigned int numChildren = node->getNumChildren();

        // Pass 1: Large objects — test against terrain depth, optionally rasterize as occluders
        for (unsigned int i = 0; i < numChildren; ++i)
        {
            osg::Node* child = node->getChild(i);
            const osg::BoundingSphere& bs = child->getBound();

            if (!bs.valid() || bs.radius() < mOccluderMinRadius)
                continue;

            // Paged chunks and other oversized objects — test visibility, rasterize stored occluders
            if (bs.radius() > mOccluderMaxRadius)
            {
                // Rasterize sub-object occluder meshes stored at chunk creation time
                if (mEnableStaticOccluders)
                {
                    if (auto* udc = child->getUserDataContainer())
                    {
                        for (unsigned int j = 0; j < udc->getNumUserObjects(); ++j)
                        {
                            if (auto* pod = dynamic_cast<PagedOccluderData*>(udc->getUserObject(j)))
                            {
                                for (const auto& occMesh : pod->mOccluderMeshes)
                                {
                                    if (occMesh.indices.empty())
                                        continue;

                                    unsigned int newTris = static_cast<unsigned int>(occMesh.indices.size() / 3);
                                    if (mMaxTriangles > 0
                                        && mCuller->getNumBuildingTris() + newTris > mMaxTriangles)
                                        continue;

                                    mCuller->rasterizeOccluder(occMesh.aabb, occMesh.vertices, occMesh.indices);
                                }
                                break; // Only one PagedOccluderData per chunk
                            }
                        }
                    }
                }

                // Test chunk visibility against terrain-only depth — paged chunks are large
                // geometry that should only be culled by terrain, not adjacent buildings.
                osg::BoundingBox pageBB;
                pageBB.expandBy(bs);
                if (mCullLargeObjects ? mCuller->testVisibleAABB(pageBB) : mCuller->testVisibleAABBTerrainOnly(pageBB))
                    child->accept(*cv);
                continue;
            }

            // Get cached occluder mesh (with AABB for visibility test)
            const OccluderMesh* mesh = getOccluderMesh(child);
            if (mesh)
                rasterizeLargeOccluder(child, *mesh, cv);

            if (mCullLargeObjects)
                continue; // traversed after every large occluder in this cell is rasterized

            // Always traverse large buildings. Do NOT gate traversal on testVisibleAABB —
            // buildings testing against a buffer that includes previously rasterized
            // buildings causes false culling (flickering) when child ordering happens to
            // place one building in front of another in the depth buffer. Large buildings
            // are correctly culled by PVS and the cell-level AABB test above; MSOC
            // is reserved for culling small objects in Pass 2.
            child->accept(*cv);
        }

        // Pass 1b (occlusion cull large objects): every large occluder in the cell is now in the
        // buffer, so test each large object against it. An object cannot hide itself (the test
        // uses its nearest depth).
        if (mCullLargeObjects)
        {
            for (unsigned int i = 0; i < numChildren; ++i)
            {
                osg::Node* child = node->getChild(i);
                const osg::BoundingSphere& bs = child->getBound();
                if (!bs.valid() || bs.radius() < mOccluderMinRadius || bs.radius() > mOccluderMaxRadius)
                    continue;
                osg::BoundingBox childBB;
                childBB.expandBy(bs);
                if (mCuller->testVisibleAABB(childBB))
                    child->accept(*cv);
            }
        }

        // Pass 2: Small objects — test against enriched depth buffer (terrain + buildings)
        for (unsigned int i = 0; i < numChildren; ++i)
        {
            osg::Node* child = node->getChild(i);
            const osg::BoundingSphere& bs = child->getBound();

            if (!bs.valid())
            {
                child->accept(*cv);
                continue;
            }

            if (bs.radius() >= mOccluderMinRadius)
                continue; // Already handled in pass 1

            // Never occlude doors — they sit flush against building surfaces
            // and are easily falsely hidden by the parent building's AABB occluder
            const auto skipOcclusion = [&] {
                bool skip = false;
                return child->getUserValue("skipOcclusion", skip) && skip;
            };

            osg::BoundingBox childBB;
            childBB.expandBy(bs);

            if (mCuller->testVisibleAABB(childBB) || skipOcclusion())
                child->accept(*cv);
            // else: occluded — skip
        }
    }
}
