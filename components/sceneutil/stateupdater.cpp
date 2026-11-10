#include "stateupdater.hpp"

#include <algorithm>

#include <osg/Fog>
#include <osg/PolygonMode>

#include "depth.hpp"
#include "rtt.hpp"
#include "statesetupdater.hpp"

#include <components/resource/scenemanager.hpp>
#include <components/sceneutil/fog.hpp>
#include <components/stereo/multiview.hpp>
#include <components/stereo/stereomanager.hpp>

namespace SceneUtil
{
    PerViewUniformStateUpdater::PerViewUniformStateUpdater(
        Resource::SceneManager* sceneManager, int opaqueTextureUnit, int opaqueColorTextureUnit)
        : mSceneManager(sceneManager)
        , mOpaqueTextureUnit(opaqueTextureUnit)
        , mOpaqueColorTextureUnit(opaqueColorTextureUnit)
    {
    }

    void PerViewUniformStateUpdater::setDefaults(osg::StateSet* stateset)
    {
        stateset->addUniform(new osg::Uniform("projectionMatrix", osg::Matrixf{}));
        if (mSkyRTT)
            stateset->addUniform(new osg::Uniform("sky", mSkyTextureUnit));
    }

    void PerViewUniformStateUpdater::apply(osg::StateSet* stateset, osg::NodeVisitor* nv)
    {
        stateset->getUniform("projectionMatrix")->set(mProjectionMatrix);
        if (mSkyRTT && nv->getVisitorType() == osg::NodeVisitor::CULL_VISITOR)
        {
            osg::Texture* skyTexture = mSkyRTT->getColorTexture(static_cast<osgUtil::CullVisitor*>(nv));
            stateset->setTextureAttribute(
                mSkyTextureUnit, skyTexture, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        }

        if (mOpaqueTextureUnit > 0)
            stateset->setTextureAttribute(mOpaqueTextureUnit,
                mSceneManager->getOpaqueDepthTex(nv->getTraversalNumber()), osg::StateAttribute::ON);
        if (mOpaqueColorTextureUnit > 0)
            stateset->setTextureAttribute(mOpaqueColorTextureUnit,
                mSceneManager->getOpaqueColorTex(nv->getTraversalNumber()), osg::StateAttribute::ON);
    }

    void PerViewUniformStateUpdater::applyLeft(osg::StateSet* stateset, osgUtil::CullVisitor* nv)
    {
        stateset->getUniform("projectionMatrix")->set(getEyeProjectionMatrix(0));
    }

    void PerViewUniformStateUpdater::applyRight(osg::StateSet* stateset, osgUtil::CullVisitor* nv)
    {
        stateset->getUniform("projectionMatrix")->set(getEyeProjectionMatrix(1));
    }

    void PerViewUniformStateUpdater::setProjectionMatrix(const osg::Matrixf& projectionMatrix)
    {
        mProjectionMatrix = projectionMatrix;
    }

    const osg::Matrixf& PerViewUniformStateUpdater::getProjectionMatrix() const
    {
        return mProjectionMatrix;
    }

    void PerViewUniformStateUpdater::enableSkyRTT(int skyTextureUnit, RTTNode* skyRTT)
    {
        mSkyTextureUnit = skyTextureUnit;
        mSkyRTT = skyRTT;
    }

    osg::Matrixf PerViewUniformStateUpdater::getEyeProjectionMatrix(int view)
    {
        return Stereo::Manager::instance().computeEyeProjection(view, AutoDepth::isReversed());
    }

    SharedUniformStateUpdater::SharedUniformStateUpdater(float skyBlendingStartCoef)
        : mSkyBlendingStartCoef(skyBlendingStartCoef)
    {
    }

    void SharedUniformStateUpdater::setDefaults(osg::StateSet* stateset)
    {
        stateset->addUniform(new osg::Uniform("near", 0.f));
        stateset->addUniform(new osg::Uniform("far", 0.f));
        stateset->addUniform(new osg::Uniform("skyBlendingStart", 0.f));
        stateset->addUniform(new osg::Uniform("screenRes", osg::Vec2f{}));
        stateset->addUniform(new osg::Uniform("isReflection", false));
        stateset->addUniform(new osg::Uniform("windSpeed", 0.0f));
        stateset->addUniform(new osg::Uniform("playerPos", osg::Vec3f(0.f, 0.f, 0.f)));
        stateset->addUniform(new osg::Uniform("useTreeAnim", false));
        if (mHeightShadowUnit >= 0)
        {
            stateset->addUniform(new osg::Uniform("heightShadowMap", mHeightShadowUnit));
            stateset->addUniform(new osg::Uniform("heightShadowTransform", osg::Vec4f()));
            stateset->addUniform(new osg::Uniform("heightShadowZRange", osg::Vec2f()));
            stateset->addUniform(new osg::Uniform("heightSkyStrength", 0.f));
        }
    }

    void SharedUniformStateUpdater::apply(osg::StateSet* stateset, osg::NodeVisitor* nv)
    {
        stateset->getUniform("near")->set(mNear);
        stateset->getUniform("far")->set(mFar);
        stateset->getUniform("skyBlendingStart")->set(std::min(mFar * mSkyBlendingStartCoef, mSkyBlendingLimit));
        stateset->getUniform("screenRes")->set(mScreenRes);
        stateset->getUniform("windSpeed")->set(mWindSpeed);
        stateset->getUniform("playerPos")->set(mPlayerPos);
        if (mHeightShadowUnit >= 0)
        {
            // the attribute alone: enabling the fixed-function texture mode fails above unit 7 on macOS
            if (mHeightShadowTexture)
                stateset->setTextureAttribute(mHeightShadowUnit, mHeightShadowTexture, osg::StateAttribute::ON);
            stateset->getUniform("heightShadowTransform")->set(mHeightShadowTransform);
            stateset->getUniform("heightShadowZRange")->set(mHeightShadowTexture ? mHeightShadowZRange : osg::Vec2f());
            stateset->getUniform("heightSkyStrength")->set(mHeightSkyStrength);
        }
    }

    void SharedUniformStateUpdater::setNear(float near)
    {
        mNear = near;
    }

    void SharedUniformStateUpdater::setFar(float far)
    {
        mFar = far;
    }

    void SharedUniformStateUpdater::setScreenRes(float width, float height)
    {
        mScreenRes = osg::Vec2f(width, height);
    }

    void SharedUniformStateUpdater::setWindSpeed(float windSpeed)
    {
        mWindSpeed = windSpeed;
    }

    void SharedUniformStateUpdater::setPlayerPos(osg::Vec3f playerPos)
    {
        mPlayerPos = playerPos;
    }

    void SharedUniformStateUpdater::enableHeightShadows(int textureUnit)
    {
        mHeightShadowUnit = textureUnit;
        reset();
    }

    void SharedUniformStateUpdater::setHeightShadows(osg::ref_ptr<osg::Texture2D> texture, const osg::Vec4f& transform,
        const osg::Vec2f& zRange, float skyStrength)
    {
        mHeightShadowTexture = std::move(texture);
        mHeightShadowTransform = transform;
        mHeightShadowZRange = zRange;
        mHeightSkyStrength = skyStrength;
    }

    void StateUpdater::setDefaults(osg::StateSet* stateset)
    {
        if (mWireframe)
        {
            osg::PolygonMode* polygonmode = new osg::PolygonMode;
            polygonmode->setMode(osg::PolygonMode::FRONT_AND_BACK, osg::PolygonMode::LINE);
            stateset->setAttributeAndModes(polygonmode, osg::StateAttribute::ON);
        }
        else
            stateset->removeAttribute(osg::StateAttribute::POLYGONMODE);

        SceneUtil::setFogColor(*stateset, mFogColor);
        SceneUtil::setFogStart(*stateset, mFogStart);
        SceneUtil::setFogEnd(*stateset, mFogEnd);
        SceneUtil::setUnderwaterFogColor(*stateset, mUnderwaterFogColor);
        SceneUtil::setUnderwaterFogStart(*stateset, mUnderwaterFogStart);
        SceneUtil::setUnderwaterFogEnd(*stateset, mUnderwaterFogEnd);
        SceneUtil::setFogDepth(*stateset, -1.f);

        stateset->addUniform(new osg::Uniform("waterHeight", mWaterHeight));
        stateset->addUniform(new osg::Uniform("waterEnabled", mWaterEnabled));
        stateset->addUniform(new osg::Uniform("waterSurface", false));
        stateset->addUniform(new osg::Uniform("cameraUnderwater", mCameraUnderwater));
    }

    void StateUpdater::apply(osg::StateSet* stateset, osg::NodeVisitor*)
    {
        configureSunAmbientOverride(mAmbientColor, stateset);

        SceneUtil::updateFogColor(*stateset, mFogColor);
        SceneUtil::updateFogStart(*stateset, mFogStart);
        SceneUtil::updateFogEnd(*stateset, mFogEnd);
        SceneUtil::updateUnderwaterFogColor(*stateset, mUnderwaterFogColor);
        SceneUtil::updateUnderwaterFogStart(*stateset, mUnderwaterFogStart);
        SceneUtil::updateUnderwaterFogEnd(*stateset, mUnderwaterFogEnd);

        stateset->getUniform("waterHeight")->set(mWaterHeight);
        stateset->getUniform("waterEnabled")->set(mWaterEnabled);
        stateset->getUniform("cameraUnderwater")->set(mCameraUnderwater);
    }

    void StateUpdater::setAmbientColor(const osg::Vec4f& col)
    {
        mAmbientColor = col;
    }

    void StateUpdater::setFogColor(const osg::Vec4f& col)
    {
        mFogColor = col;
    }

    void StateUpdater::setFogStart(float start)
    {
        mFogStart = start;
    }

    void StateUpdater::setFogEnd(float end)
    {
        mFogEnd = end;
    }

    void StateUpdater::setUnderwaterFogColor(const osg::Vec4f& col)
    {
        mUnderwaterFogColor = col;
    }

    void StateUpdater::setUnderwaterFogStart(float start)
    {
        mUnderwaterFogStart = start;
    }

    void StateUpdater::setUnderwaterFogEnd(float end)
    {
        mUnderwaterFogEnd = end;
    }

    void StateUpdater::setWaterHeight(float waterHeight)
    {
        mWaterHeight = waterHeight;
    }

    void StateUpdater::setWaterEnabled(bool enabled)
    {
        mWaterEnabled = enabled;
    }

    void StateUpdater::setCameraUnderwater(bool underwater)
    {
        mCameraUnderwater = underwater;
    }

    void StateUpdater::setWireframe(bool wireframe)
    {
        if (mWireframe != wireframe)
        {
            mWireframe = wireframe;
            reset();
        }
    }

    bool StateUpdater::getWireframe() const
    {
        return mWireframe;
    }

}
