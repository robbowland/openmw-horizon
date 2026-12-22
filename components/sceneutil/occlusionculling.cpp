#include "occlusionculling.hpp"

#include <MaskedOcclusionCulling.h>

#include <algorithm>
#include <array>
#include <limits>

namespace SceneUtil
{
    OcclusionCuller::OcclusionCuller(unsigned int bufferWidth, unsigned int bufferHeight)
        : mMOC(nullptr)
        , mMOCTerrainOnly(nullptr)
    {
        // Width must be multiple of 8, height multiple of 4
        bufferWidth = (bufferWidth + 7) & ~7u;
        bufferHeight = (bufferHeight + 3) & ~3u;

        mMOC = MaskedOcclusionCulling::Create();
        if (mMOC)
        {
            mMOC->SetResolution(bufferWidth, bufferHeight);
            mMOC->SetNearClipPlane(0.1f);
        }
        mMOCTerrainOnly = MaskedOcclusionCulling::Create();
        if (mMOCTerrainOnly)
        {
            mMOCTerrainOnly->SetResolution(bufferWidth, bufferHeight);
            mMOCTerrainOnly->SetNearClipPlane(0.1f);
        }
    }

    OcclusionCuller::~OcclusionCuller()
    {
        if (mMOC)
            MaskedOcclusionCulling::Destroy(mMOC);
        if (mMOCTerrainOnly)
            MaskedOcclusionCulling::Destroy(mMOCTerrainOnly);
    }

    void OcclusionCuller::beginFrame(const osg::Matrixd& viewMatrix, const osg::Matrixd& projectionMatrix)
    {
        mFrameActive = false;
        if (!mMOC)
            return;

        mMOC->ClearBuffer();
        if (mMOCTerrainOnly)
            mMOCTerrainOnly->ClearBuffer();
        mViewProjection = viewMatrix * projectionMatrix;

        const double* vpDouble = mViewProjection.ptr();
        for (int i = 0; i < 16; ++i)
            mVPFloat[i] = static_cast<float>(vpDouble[i]);

        mNumOccluded = 0;
        mNumTested = 0;
        mNumBuildingOccluders = 0;
        mNumBuildingTris = 0;
        mNumBuildingVerts = 0;
        mMeshBuildsThisFrame = 0;
        mFrameActive = true;
    }

    void OcclusionCuller::rasterizeTerrainOccluder(
        const std::vector<osg::Vec3f>& worldPositions, const std::vector<unsigned int>& indices)
    {
        if (!mFrameActive || worldPositions.empty() || indices.empty())
            return;

        // Terrain can be seen from below at its edges, so both sides of it count.
        // It goes into both buffers so buildings can be tested against terrain-only
        // depth (via testVisibleAABBTerrainOnly). Rasterize once into the terrain-only
        // buffer and merge it into the (freshly cleared) full buffer.
        if (!mMOCTerrainOnly)
        {
            renderTriangles(mMOC, worldPositions, indices, MaskedOcclusionCulling::BACKFACE_NONE);
            return;
        }
        renderTriangles(mMOCTerrainOnly, worldPositions, indices, MaskedOcclusionCulling::BACKFACE_NONE);
        mMOC->MergeBuffer(mMOCTerrainOnly);
    }

    void OcclusionCuller::renderTriangles(MaskedOcclusionCulling* moc, const std::vector<osg::Vec3f>& worldPositions,
        const std::vector<unsigned int>& indices, int backFaces) const
    {
        // Vec3f layout: stride=12 bytes, yOffset=4, zOffset=8
        // MOC treats (x,y,z) as (x,y,w_component) and transforms via the VP matrix
        const MaskedOcclusionCulling::VertexLayout vtxLayout(12, 4, 8);
        moc->RenderTriangles(reinterpret_cast<const float*>(worldPositions.data()), indices.data(),
            static_cast<int>(indices.size() / 3), mVPFloat,
            static_cast<MaskedOcclusionCulling::BackfaceWinding>(backFaces), MaskedOcclusionCulling::CLIP_PLANE_ALL,
            vtxLayout);
    }

    void OcclusionCuller::rasterizeOccluder(const osg::BoundingBox& bounds,
        const std::vector<osg::Vec3f>& worldPositions, const std::vector<unsigned int>& indices)
    {
        // An occluder off the screen, or wholly behind what is already in the buffer, adds nothing to it.
        if (!mFrameActive || indices.empty() || testAABB(mMOC, bounds) != MaskedOcclusionCulling::VISIBLE)
            return;

        // The back of a wall is not drawn, so it must not hide anything either.
        renderTriangles(mMOC, worldPositions, indices, MaskedOcclusionCulling::BACKFACE_CW);
        ++mNumBuildingOccluders;
        mNumBuildingTris += static_cast<unsigned int>(indices.size() / 3);
        mNumBuildingVerts += static_cast<unsigned int>(worldPositions.size());
    }

    int OcclusionCuller::testAABB(MaskedOcclusionCulling* moc, const osg::BoundingBox& worldBB) const
    {
        // Clip coordinates of the box's corner at its minimum, and what its three edges from there add to them.
        // Doubles, as world coordinates reach hundreds of thousands of units.
        const osg::Matrixd& m = mViewProjection;
        const osg::Vec3d min = worldBB._min;
        const osg::Vec3d size = osg::Vec3d(worldBB._max) - min;
        constexpr std::array<int, 3> xyw = { 0, 1, 3 };
        double corner[3];
        double edge[3][3];
        for (int i = 0; i < 3; ++i)
        {
            corner[i] = min.x() * m(0, xyw[i]) + min.y() * m(1, xyw[i]) + min.z() * m(2, xyw[i]) + m(3, xyw[i]);
            for (int axis = 0; axis < 3; ++axis)
                edge[axis][i] = size[axis] * m(axis, xyw[i]);
        }

        enum Outside : unsigned int
        {
            Left = 1,
            Right = 2,
            Below = 4,
            Above = 8,
            Behind = 16,
        };
        unsigned int outsideAll = Left | Right | Below | Above | Behind;
        unsigned int outsideAny = 0;
        float ndcMinX = 1.0f, ndcMinY = 1.0f;
        float ndcMaxX = -1.0f, ndcMaxY = -1.0f;
        float wMin = std::numeric_limits<float>::max();
        for (int i = 0; i < 8; ++i)
        {
            double clip[3] = { corner[0], corner[1], corner[2] };
            for (int axis = 0; axis < 3; ++axis)
                if (i & (1 << axis))
                    for (int j = 0; j < 3; ++j)
                        clip[j] += edge[axis][j];
            const auto [x, y, w] = clip;
            const unsigned int outside = (x < -w ? Left : 0) | (x > w ? Right : 0) | (y < -w ? Below : 0)
                | (y > w ? Above : 0) | (w <= 0 ? Behind : 0);
            outsideAll &= outside;
            outsideAny |= outside;
            if (w <= 0)
                continue;
            const float ndcX = static_cast<float>(x / w);
            const float ndcY = static_cast<float>(y / w);
            ndcMinX = std::min(ndcMinX, ndcX);
            ndcMinY = std::min(ndcMinY, ndcY);
            ndcMaxX = std::max(ndcMaxX, ndcX);
            ndcMaxY = std::max(ndcMaxY, ndcY);
            wMin = std::min(wMin, static_cast<float>(w));
        }

        if (outsideAll != 0)
            return MaskedOcclusionCulling::VIEW_CULLED;
        // The box reaches behind the camera, so nothing in the buffer is nearer than all of it.
        if (outsideAny & Behind)
            return MaskedOcclusionCulling::VISIBLE;

        return moc->TestRect(
            std::max(ndcMinX, -1.0f), std::max(ndcMinY, -1.0f), std::min(ndcMaxX, 1.0f), std::min(ndcMaxY, 1.0f), wMin);
    }

    bool OcclusionCuller::testVisibleAABBTerrainOnly(const osg::BoundingBox& worldBB) const
    {
        if (!mFrameActive || !mMOCTerrainOnly)
            return true;
        // No mNumTested/mNumOccluded tracking for terrain-only tests — those stats
        // are for the main (full) buffer tests used to measure culling effectiveness.
        return testAABB(mMOCTerrainOnly, worldBB) == MaskedOcclusionCulling::VISIBLE;
    }

    bool OcclusionCuller::testVisibleAABB(const osg::BoundingBox& worldBB) const
    {
        if (!mFrameActive)
            return true;

        ++mNumTested;
        const int result = testAABB(mMOC, worldBB);
        if (result == MaskedOcclusionCulling::OCCLUDED)
            ++mNumOccluded;
        return result == MaskedOcclusionCulling::VISIBLE;
    }

    void OcclusionCuller::computePixelDepthBuffer(float* depthData) const
    {
        if (mMOC)
            mMOC->ComputePixelDepthBuffer(depthData, true); // flipY for OpenGL bottom-to-top
    }

    void OcclusionCuller::getResolution(unsigned int& width, unsigned int& height) const
    {
        if (mMOC)
            mMOC->GetResolution(width, height);
        else
        {
            width = 0;
            height = 0;
        }
    }
}
