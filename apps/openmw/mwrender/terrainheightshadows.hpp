#ifndef OPENMW_MWRENDER_TERRAINHEIGHTSHADOWS_H
#define OPENMW_MWRENDER_TERRAINHEIGHTSHADOWS_H

#include <atomic>
#include <memory>
#include <vector>

#include <osg/Vec2f>
#include <osg/Vec2i>
#include <osg/Vec3f>
#include <osg/Vec4f>
#include <osg/ref_ptr>

#include <components/esm/refid.hpp>

namespace osg
{
    class Camera;
    class Group;
    class Image;
    class Texture2D;
}

namespace SceneUtil
{
    class SharedUniformStateUpdater;
    class WorkQueue;
}

namespace MWRender
{
    class TerrainStorage;
    class HeightShadowWork;
    class HeightShadowUpload;

    /// Sun shadows of the land and what stands on it out to the view distance ([Shadows] distant terrain shadows),
    /// after Skyrim Community Shaders' Terrain Shadows: a grid of the land's heights around the player (a texel per
    /// land vertex), raised by the tops of the objects seen from straight above (a capture of the scene, once per
    /// grid, a tile at a time), swept along the sun's direction into the height above which each point sees the
    /// sun: the land alone and the land with its objects, each for the sun a degree lower and a degree higher (a soft
    /// edge). Built on the work queue when the sun turns or the player moves far from the grid's centre; a new sweep
    /// reaches the texture a slab of rows a frame. shadows_fragment.glsl compares a fragment's height with them: the
    /// land alone within the shadow maps' range (they shade with the objects themselves), with the objects beyond.
    class TerrainHeightShadows
    {
    public:
        TerrainHeightShadows(SceneUtil::SharedUniformStateUpdater* uniforms, int textureUnit,
            SceneUtil::WorkQueue* workQueue, TerrainStorage* storage, osg::Group* sceneRoot);
        ~TerrainHeightShadows();

        /// \param towardsSun the sunlight's direction, towards the sun
        /// \param exterior the land is shown (not indoors or in a quasi-exterior)
        void update(const osg::Vec3f& playerPos, const osg::Vec3f& towardsSun, bool exterior, ESM::RefId worldspace);

    private:
        void schedule(osg::Vec2i origin, ESM::RefId worldspace, const osg::Vec3f& towardsSun,
            std::shared_ptr<const std::vector<float>> heights, std::shared_ptr<const std::vector<float>> objects,
            std::shared_ptr<const std::vector<float>> depth, std::shared_ptr<const std::vector<float>> sky);
        void applyResult();
        void startCapture();
        void renderTile();
        void stepCapture();

        SceneUtil::SharedUniformStateUpdater* mUniforms;
        SceneUtil::WorkQueue* mWorkQueue;
        TerrainStorage* mStorage;
        std::shared_ptr<HeightShadowWork> mWork;
        std::shared_ptr<const std::vector<float>> mHeights;
        std::shared_ptr<const std::vector<float>> mObjects;
        std::shared_ptr<const std::vector<float>> mSky;
        osg::Vec2i mOrigin;
        ESM::RefId mWorldspace;
        osg::Vec3f mTowardsSun;
        osg::ref_ptr<osg::Texture2D> mTexture;
        osg::ref_ptr<HeightShadowUpload> mUpload;
        osg::Vec4f mTransform;
        osg::Vec2f mZRange;

        osg::ref_ptr<osg::Camera> mCapture;
        osg::ref_ptr<osg::Image> mCaptureImage;
        std::atomic_bool mCaptureDone{ false };
        bool mCapturing = false;
        osg::Vec2i mCaptureOrigin;
        int mCaptureTile = 0;
        std::shared_ptr<std::vector<float>> mCaptureTops;
        std::shared_ptr<const std::vector<float>> mCaptureDepth;
        bool mObjectsScheduled = false;
        int mFramesSinceGrid = 0;
    };
}

#endif
