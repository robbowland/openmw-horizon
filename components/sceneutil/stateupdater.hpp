#ifndef OPENMW_COMPONENTS_SCENEUTIL_STATEUPDATER_H
#define OPENMW_COMPONENTS_SCENEUTIL_STATEUPDATER_H

#include <osg/Matrixf>
#include <osg/Texture2D>
#include <osg/Vec2f>
#include <osg/Vec3f>
#include <osg/Vec4f>

#include <components/sceneutil/statesetupdater.hpp>

#include <limits>

namespace osg
{
    class StateSet;
}

namespace Resource
{
    class SceneManager;
}

namespace SceneUtil
{
    class RTTNode;

    class PerViewUniformStateUpdater final : public StateSetUpdater
    {
    public:
        PerViewUniformStateUpdater(
            Resource::SceneManager* sceneManager, int opaqueTextureUnit = -1, int opaqueColorTextureUnit = -1);

        void setDefaults(osg::StateSet* stateset) override;

        void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override;

        void applyLeft(osg::StateSet* stateset, osgUtil::CullVisitor* nv) override;

        void applyRight(osg::StateSet* stateset, osgUtil::CullVisitor* nv) override;

        void setProjectionMatrix(const osg::Matrixf& projectionMatrix);

        const osg::Matrixf& getProjectionMatrix() const;

        void enableSkyRTT(int skyTextureUnit, RTTNode* skyRTT);

    private:
        osg::Matrixf getEyeProjectionMatrix(int view);

        osg::Matrixf mProjectionMatrix;
        int mSkyTextureUnit = -1;
        RTTNode* mSkyRTT = nullptr;

        Resource::SceneManager* mSceneManager;
        int mOpaqueTextureUnit = -1;
        int mOpaqueColorTextureUnit = -1;
    };

    class SharedUniformStateUpdater : public StateSetUpdater
    {
    public:
        SharedUniformStateUpdater(float skyBlendingStartCoef);

        void setDefaults(osg::StateSet* stateset) override;
        void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override;
        void setNear(float near);

        void setFar(float far);

        /// Sky blending starts no later than this distance (default: unlimited, i.e. the start coefficient alone).
        void setSkyBlendingLimit(float limit) { mSkyBlendingLimit = limit; }

        void setScreenRes(float width, float height);

        void setWindSpeed(float windSpeed);

        void setPlayerPos(osg::Vec3f playerPos);

        /// Distant terrain shadows (MWRender::TerrainHeightShadows) on this texture unit.
        void enableHeightShadows(int textureUnit);

        /// The height shadow map, world xy to its uv (scale, offset) and the heights its channels span (off while
        /// the first is not below the second).
        void setHeightShadows(osg::ref_ptr<osg::Texture2D> texture, const osg::Vec4f& transform,
            const osg::Vec2f& zRange, float skyStrength);

    private:
        float mNear = 0.f;
        float mFar = 0.f;
        float mWindSpeed = 0.f;
        float mSkyBlendingStartCoef = 0.f;
        float mSkyBlendingLimit = std::numeric_limits<float>::max();
        osg::Vec3f mPlayerPos;
        osg::Vec2f mScreenRes;
        int mHeightShadowUnit = -1;
        osg::ref_ptr<osg::Texture2D> mHeightShadowTexture;
        osg::Vec4f mHeightShadowTransform;
        osg::Vec2f mHeightShadowZRange;
        float mHeightSkyStrength = 0.f;
    };

    class StateUpdater : public StateSetUpdater
    {
    public:
        void setDefaults(osg::StateSet* stateset) override;

        void apply(osg::StateSet* stateset, osg::NodeVisitor*) override;

        void setAmbientColor(const osg::Vec4f& col);

        void setFogColor(const osg::Vec4f& col);

        void setFogStart(float start);

        void setFogEnd(float end);

        void setUnderwaterFogColor(const osg::Vec4f& col);

        void setUnderwaterFogStart(float start);

        void setUnderwaterFogEnd(float end);

        void setWireframe(bool wireframe);
        bool getWireframe() const;

        void setWaterHeight(float waterHeight);

        void setWaterEnabled(bool enabled);

        void setCameraUnderwater(bool underwater);

    private:
        osg::Vec4f mAmbientColor;
        osg::Vec4f mFogColor;
        float mFogStart = 0.f;
        float mFogEnd = 0.f;
        osg::Vec4f mUnderwaterFogColor;
        float mUnderwaterFogStart = 0.f;
        float mUnderwaterFogEnd = 0.f;
        bool mWireframe = false;
        float mWaterHeight = 0.f;
        bool mWaterEnabled = false;
        bool mCameraUnderwater = false;
    };
}

#endif
