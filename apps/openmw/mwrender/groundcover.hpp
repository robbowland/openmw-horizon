#ifndef OPENMW_MWRENDER_GROUNDCOVER_H
#define OPENMW_MWRENDER_GROUNDCOVER_H

#include <components/esm3/loadcell.hpp>
#include <components/resource/scenemanager.hpp>
#include <components/terrain/quadtreeworld.hpp>
#include <components/vfs/pathutil.hpp>

#include <map>
#include <mutex>

namespace MWWorld
{
    class ESMStore;
    class GroundcoverStore;
}
namespace osg
{
    class Program;
}
namespace Terrain
{
    class Storage;
}

namespace MWRender
{
    typedef std::tuple<osg::Vec2f, float> GroundcoverChunkId; // Center, Size
    class Groundcover : public Resource::NodeResourceManager<GroundcoverChunkId>,
                        public Terrain::QuadTreeWorld::ChunkManager
    {
    public:
        Groundcover(Resource::SceneManager* sceneManager, float density, float distantDensity, float nearDensity,
            float viewDistance, const MWWorld::GroundcoverStore& store, Terrain::Storage* terrainStorage);
        ~Groundcover();

        /// Far cards (local): draw a share of the clumps as camera-facing cards (meshes/grass_far/<model>) with the
        /// "groundcovercard" shaders, out to this instance's view distance; chunks under half a cell are skipped.
        /// Draw far cards from where the grass starts to fade (fromDistance) out to this manager's view distance.
        void setCards(float density, float fromDistance);

        osg::ref_ptr<osg::Node> getChunk(float size, const osg::Vec2f& center, unsigned char lod, unsigned int lodFlags,
            bool activeGrid, const osg::Vec3f& viewPoint, bool compile) override;

        unsigned int getNodeMask() override;

        void reportStats(unsigned int frameNumber, osg::Stats* stats) const override;

        struct GroundcoverEntry
        {
            ESM::Position mPos;
            float mScale;

            GroundcoverEntry(const ESM::CellRef& ref)
                : mPos(ref.mPos)
                , mScale(ref.mScale)
            {
            }

            GroundcoverEntry(const ESM::Position& pos, float scale)
                : mPos(pos)
                , mScale(scale)
            {
            }
        };

    private:
        using InstanceMap = std::map<VFS::Path::Normalized, std::vector<GroundcoverEntry>, std::less<>>;

        Resource::SceneManager* mSceneManager;
        float mDensity;
        float mDistantDensity;
        float mNearDensity;
        // Far cards (local): this instance draws each clump's card (meshes/grass_far/...) instead of its model
        bool mCards = false;
        float mCardDensity = 0.25f;
        float mCardsFrom = 0.f;
        std::map<VFS::Path::Normalized, VFS::Path::Normalized, std::less<>> mCardModels;
        std::mutex mCardModelsMutex; // getChunk runs on the cull thread and the preload threads at once
        osg::ref_ptr<osg::StateSet> mStateset;
        osg::ref_ptr<osg::Program> mProgramTemplate;
        const MWWorld::GroundcoverStore& mGroundcoverStore;
        Terrain::Storage* mTerrainStorage;

        osg::ref_ptr<osg::Node> createChunk(InstanceMap& instances, const osg::Vec2f& center);
        // Returns the number of near copies added
        std::size_t collectInstances(
            InstanceMap& instances, float size, const osg::Vec2f& center, float keep, float extraCopies);
    };
}

#endif
