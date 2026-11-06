#ifndef OPENMW_MWRENDER_PRECIPITATIONOCCLUSION_H
#define OPENMW_MWRENDER_PRECIPITATIONOCCLUSION_H

#include <osg/Camera>
#include <osg/Texture2D>

#include <optional>

namespace MWRender
{
    class PrecipitationOccluder
    {
    public:
        PrecipitationOccluder(osg::Group* skyNode, osg::Group* sceneNode, osg::Group* rootNode, osg::Camera* camera);

        void update();

        void enable();

        void disable();

        void updateRange(const osg::Vec3f range);

        /// The way the rain falls (unit, downwards): the map looks along it, so cover shelters on its lee side.
        void setDirection(const osg::Vec3f& direction);

        // the top-down depth of what covers the ground round the camera, for the post-process (wet only what is open
        // to the sky): world to its clip space, and whether it is being drawn
        osg::Texture2D* getDepthTexture() const { return mDepthTexture.get(); }
        osg::Matrixf getDepthSpaceMatrix() const;
        bool isActive() const { return mEnabled && mRange.has_value(); }
        bool isEnabled() const { return mEnabled; }

    private:
        osg::Group* mSkyNode;
        osg::Group* mSceneNode;
        osg::Group* mRootNode;
        osg::ref_ptr<osg::Callback> mSkyCullCallback;
        osg::ref_ptr<osg::Camera> mCamera;
        osg::ref_ptr<osg::Camera> mSceneCamera;
        osg::ref_ptr<osg::Texture2D> mDepthTexture;
        std::optional<osg::Vec3f> mRange;
        bool mEnabled = false;
        // where the map was last drawn from: the cover is static, so it is redrawn only once the camera has moved
        std::optional<osg::Vec3f> mDrawnAt;
        osg::Vec3f mDirection{ 0.f, 0.f, -1.f };
        osg::Vec3f mDrawnDirection{ 0.f, 0.f, -1.f };
    };
}

#endif
