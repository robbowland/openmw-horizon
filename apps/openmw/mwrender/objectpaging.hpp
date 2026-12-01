#ifndef OPENMW_MWRENDER_OBJECTPAGING_H
#define OPENMW_MWRENDER_OBJECTPAGING_H

#include "detailclip.hpp"
#include "pagedref.hpp"
#include "pagingchunk.hpp"

#include <components/esm3/refnum.hpp>
#include <components/resource/resourcemanager.hpp>
#include <components/terrain/quadtreeworld.hpp>

#include <osg/ref_ptr>

#include <atomic>
#include <mutex>

namespace Resource
{
    class SceneManager;
}

namespace SceneUtil
{
    class OcclusionCuller;
}

namespace MWRender
{

    class ObjectPaging : public Resource::NodeResourceManager<ChunkId>, public Terrain::QuadTreeWorld::ChunkManager
    {
    public:
        ObjectPaging(Resource::SceneManager* sceneManager, ESM::RefId worldspace);
        ~ObjectPaging() = default;

        osg::ref_ptr<osg::Node> getChunk(float size, const osg::Vec2f& center, unsigned char lod, unsigned int lodFlags,
            bool activeGrid, const osg::Vec3f& viewPoint, bool compile) override;

        osg::ref_ptr<osg::Node> createChunk(float size, const osg::Vec2f& center, bool activeGrid,
            const osg::Vec3f& viewPoint, bool compile, unsigned char lod);

        unsigned int getNodeMask() override;

        /// @return true if view needs rebuild
        bool enableObject(int type, ESM::RefNum refnum, const osg::Vec3f& pos, const osg::Vec2i& cell, bool enabled);

        /// @return true if view needs rebuild
        bool blacklistObject(int type, ESM::RefNum refnum, const osg::Vec3f& pos, const osg::Vec2i& cell);

        void clear();

        /// Must be called after clear() before rendering starts.
        /// @return true if view needs rebuild
        bool unlockCache();

        void reportStats(unsigned int frameNumber, osg::Stats* stats) const override;

        void getPagedRefnums(const osg::Vec4i& activeGrid, std::vector<PagedRefKey>& out);

        void setOcclusionCuller(SceneUtil::OcclusionCuller* culler, unsigned int maxTriangles);

        /// Clip chunks at the detail distance and build none whose quad tree LOD level is outside [minLod, maxLod].
        void setDetailClip(DetailClip* clip, unsigned int minLod, unsigned int maxLod);

        /// Make this the landmark layer: only objects with a scaled bounding radius of at least `radius` (or at
        /// least `lodRadius` when they have a distant `_dist` mesh), drawn out to the far clip regardless of the
        /// detail distance, with `minSize` as their angular size limit (0 keeps 'object paging min size') and
        /// `mergeFactor` in place of 'object paging merge factor' (0 keeps it).
        /// Must be called before any chunk is built.
        void setLandmark(float minSize, float radius, float lodRadius, float coarseDistance, float mergeFactor);

        /// For the detail layer: leave the landmark layer's objects (see setLandmark) to it.
        void setLandmarkRadius(float radius, float lodRadius)
        {
            mLandmarkRadius = radius;
            mLandmarkLodRadius = lodRadius;
        }

    private:
        Resource::SceneManager* mSceneManager;
        osg::ref_ptr<SceneUtil::OcclusionCuller> mOcclusionCuller;
        osg::ref_ptr<DetailClip> mDetailClip;
        std::atomic<unsigned int> mDetailMinLod{ 0 };
        std::atomic<unsigned int> mDetailMaxLod{ ~0u };
        bool mLandmark = false;
        float mLandmarkRadius = 0.f;
        float mLandmarkLodRadius = 0.f;
        float mLandmarkCoarseDistance = 0.f;
        unsigned int mMaxTriangles = 30000;
        bool mActiveGrid;
        bool mDebugBatches;
        float mMergeFactor;
        float mMinSize;
        float mMinSizeMergeFactor;
        float mMinSizeCostMultiplier;

        std::mutex mRefTrackerMutex;
        struct RefTracker
        {
            std::set<PagedRefKey> mDisabled;
            std::set<PagedRefKey> mBlacklist;
            bool operator==(const RefTracker& other) const
            {
                return mDisabled == other.mDisabled && mBlacklist == other.mBlacklist;
            }
        };
        RefTracker mRefTracker;
        RefTracker mRefTrackerNew;
        bool mRefTrackerLocked;

        const RefTracker& getRefTracker() const { return mRefTracker; }
        RefTracker& getWritableRefTracker() { return mRefTrackerLocked ? mRefTrackerNew : mRefTracker; }

        std::mutex mSizeCacheMutex;
        typedef std::map<PagedRefKey, float> SizeCache;
        SizeCache mSizeCache;

        std::mutex mLODNameCacheMutex;
        typedef std::pair<std::string, unsigned char> LODNameCacheKey; // Key: mesh name, lod level
        using LODNameCache = std::map<LODNameCacheKey, VFS::Path::Normalized>; // Cache: key, mesh name to use
        LODNameCache mLODNameCache;
    };

    struct RefnumMarker
    {
        ESM::RefNum mRefnum;
        unsigned int mNumVertices = 0;
    };
}

#endif
