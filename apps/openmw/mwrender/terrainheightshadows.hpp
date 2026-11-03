#ifndef OPENMW_MWRENDER_TERRAINHEIGHTSHADOWS_H
#define OPENMW_MWRENDER_TERRAINHEIGHTSHADOWS_H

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

    /// Sun shadows of the land out to the view distance ([Shadows] distant terrain shadows), after Skyrim Community
    /// Shaders' Terrain Shadows: a grid of the land's heights around the player (a texel per land vertex) swept along
    /// the sun's direction into the height above which each point sees the sun. Two heights, for the sun a degree
    /// lower and a degree higher, give a soft edge. Built on the work queue when the sun turns or the player moves
    /// far from the grid's centre; shadows_fragment.glsl compares a fragment's height with them.
    class TerrainHeightShadows
    {
    public:
        TerrainHeightShadows(SceneUtil::SharedUniformStateUpdater* uniforms, int textureUnit,
            SceneUtil::WorkQueue* workQueue, TerrainStorage* storage);
        ~TerrainHeightShadows();

        /// \param towardsSun the sunlight's direction, towards the sun
        /// \param exterior the land is shown (not indoors or in a quasi-exterior)
        void update(const osg::Vec3f& playerPos, const osg::Vec3f& towardsSun, bool exterior, ESM::RefId worldspace);

    private:
        void schedule(osg::Vec2i origin, ESM::RefId worldspace, const osg::Vec3f& towardsSun, bool newHeights);
        void applyResult();

        SceneUtil::SharedUniformStateUpdater* mUniforms;
        SceneUtil::WorkQueue* mWorkQueue;
        TerrainStorage* mStorage;
        std::shared_ptr<HeightShadowWork> mWork;
        std::shared_ptr<const std::vector<float>> mHeights;
        osg::Vec2i mOrigin;
        ESM::RefId mWorldspace;
        osg::Vec3f mTowardsSun;
        osg::ref_ptr<osg::Texture2D> mTexture;
        osg::Vec4f mTransform;
        osg::Vec2f mZRange;
    };
}

#endif
