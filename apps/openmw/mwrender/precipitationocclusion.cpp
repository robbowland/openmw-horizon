#include "precipitationocclusion.hpp"

#include <algorithm>
#include <cassert>

#include <osgUtil/CullVisitor>

#include <components/misc/constants.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/resource/scenemanager.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/util.hpp>
#include <components/settings/values.hpp>
#include <components/shader/shadermanager.hpp>

#include "../mwbase/environment.hpp"

#include "vismask.hpp"

namespace
{
    class PrecipitationOcclusionUpdater : public SceneUtil::StateSetUpdater
    {
    public:
        PrecipitationOcclusionUpdater(osg::ref_ptr<osg::Texture2D> depthTexture)
            : mDepthTexture(std::move(depthTexture))
        {
        }

    private:
        void setDefaults(osg::StateSet* stateset) override
        {
            stateset->setTextureAttribute(3, mDepthTexture);
            stateset->addUniform(new osg::Uniform("orthoDepthMap", 3));
            stateset->addUniform(new osg::Uniform("depthSpaceMatrix", mDepthSpaceMatrix));
        }
        void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override
        {
            osg::Camera* camera = nv->asCullVisitor()->getCurrentCamera();
            stateset->getUniform("depthSpaceMatrix")->set(camera->getViewMatrix() * camera->getProjectionMatrix());
        }

        osg::Matrixf mDepthSpaceMatrix;
        osg::ref_ptr<osg::Texture2D> mDepthTexture;
    };

    class DepthCameraUpdater : public SceneUtil::StateSetUpdater
    {
    public:
        DepthCameraUpdater()
            : mDummyTexture(new osg::Texture2D)
        {
            mDummyTexture->setInternalFormat(GL_RGB);
            mDummyTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
            mDummyTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
            mDummyTexture->setTextureSize(1, 1);

            Shader::ShaderManager& shaderMgr
                = MWBase::Environment::get().getResourceSystem()->getSceneManager()->getShaderManager();
            mProgram = shaderMgr.getProgram("depthclipped");
        }

    private:
        void setDefaults(osg::StateSet* stateset) override
        {
            stateset->addUniform(new osg::Uniform("projectionMatrix", osg::Matrixf()));
            stateset->addUniform(new osg::Uniform("skinned", false));
            stateset->setAttributeAndModes(mProgram, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
            stateset->setTextureAttribute(0, mDummyTexture);
            stateset->setRenderBinDetails(
                osg::StateSet::OPAQUE_BIN, "RenderBin", osg::StateSet::OVERRIDE_PROTECTED_RENDERBIN_DETAILS);
        }
        void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override
        {
            osg::Camera* camera = nv->asCullVisitor()->getCurrentCamera();
            stateset->getUniform("projectionMatrix")->set(camera->getProjectionMatrix());
        }

        osg::Matrixf mProjectionMatrix;
        osg::ref_ptr<osg::Texture2D> mDummyTexture;
        osg::ref_ptr<osg::Program> mProgram;
    };
}

namespace MWRender
{
    PrecipitationOccluder::PrecipitationOccluder(
        osg::Group* skyNode, osg::Group* sceneNode, osg::Group* rootNode, osg::Camera* camera)
        : mSkyNode(skyNode)
        , mSceneNode(sceneNode)
        , mRootNode(rootNode)
        , mSceneCamera(camera)
    {
        // the post-process wets only what is open to the sky (pass_rain_occlusion), so the map reaches past the
        // particles' few metres: 3000 units round the camera, 3 units a texel
        constexpr int rttSize = 1024;

        mDepthTexture = new osg::Texture2D;
        mDepthTexture->setTextureSize(rttSize, rttSize);
        mDepthTexture->setSourceFormat(GL_DEPTH_COMPONENT);
        mDepthTexture->setInternalFormat(GL_DEPTH_COMPONENT24);
        mDepthTexture->setSourceType(GL_UNSIGNED_INT);
        mDepthTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_BORDER);
        mDepthTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_BORDER);
        mDepthTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
        mDepthTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        mDepthTexture->setBorderColor(
            SceneUtil::AutoDepth::isReversed() ? osg::Vec4(0, 0, 0, 0) : osg::Vec4(1, 1, 1, 1));

        mCamera = new osg::Camera;
        mCamera->setComputeNearFarMode(osg::CullSettings::DO_NOT_COMPUTE_NEAR_FAR);
        mCamera->setRenderOrder(osg::Camera::PRE_RENDER);
        mCamera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
        mCamera->setReferenceFrame(osg::Camera::ABSOLUTE_RF_INHERIT_VIEWPOINT);
        mCamera->setNodeMask(Mask_RenderToTexture);
        // The land too (rain cover terrain): a post-process shader can then find the hollows where rain collects.
        mCamera->setCullMask(Mask_Scene | Mask_Object | Mask_Static
            | (Settings::shaders().mRainCoverTerrain ? Mask_Terrain : 0u));
        mCamera->setViewport(0, 0, rttSize, rttSize);
        mCamera->attach(osg::Camera::DEPTH_BUFFER, mDepthTexture);
        mCamera->addChild(mSceneNode);
        mCamera->setSmallFeatureCullingPixelSize(
            Settings::shaders().mWeatherParticleOcclusionSmallFeatureCullingPixelSize);

        SceneUtil::setCameraClearDepth(mCamera);
    }

    void PrecipitationOccluder::update()
    {
        if (!mRange.has_value())
            return;

        const osg::Vec3 pos = mSceneCamera->getInverseViewMatrix().getTrans();

        // Roofs and awnings do not move: draw the map again only when the camera is a tenth of its width from where
        // it was drawn (the shaders fade its last tenth to open, so what they see stays covered), or its range
        // changed. Between, the camera is left out of the frame and the texture keeps its depth; the matrices stay
        // those it was drawn with.
        // A change of the rain's slant by more than two degrees also draws it again.
        if (mDrawnAt.has_value())
        {
            const osg::Vec3f moved = pos - *mDrawnAt;
            const float limit = 0.1f * std::min(mRange->x(), mRange->y());
            if (moved.length2() < limit * limit && mDirection * mDrawnDirection > std::cos(osg::DegreesToRadians(2.f)))
            {
                mCamera->setNodeMask(0);
                return;
            }
        }
        mCamera->setNodeMask(Mask_RenderToTexture);
        mDrawnAt = pos;
        mDrawnDirection = mDirection;

        // The map looks along the rain (straight down in still air), from above everything in range to below it.
        const float depth = (mRange->z() + Constants::CellSizeInUnits) / std::max(-mDirection.z(), 0.5f);
        const float near = 0;
        const float far = 2.f * depth;

        const float left = -mRange->x() / 2;
        const float right = -left;
        const float top = mRange->y() / 2;
        const float bottom = -top;

        if (SceneUtil::AutoDepth::isReversed())
        {
            mCamera->setProjectionMatrix(
                SceneUtil::getReversedZProjectionMatrixAsOrtho(left, right, bottom, top, near, far));
        }
        else
        {
            mCamera->setProjectionMatrix(osg::Matrixf::ortho(left, right, bottom, top, near, far));
        }

        mCamera->setViewMatrixAsLookAt(pos - mDirection * depth, pos + mDirection * depth, osg::Vec3(0, 1, 0));
    }

    void PrecipitationOccluder::setDirection(const osg::Vec3f& direction)
    {
        mDirection = direction;
    }

    osg::Matrixf PrecipitationOccluder::getDepthSpaceMatrix() const
    {
        return mCamera->getViewMatrix() * mCamera->getProjectionMatrix();
    }

    void PrecipitationOccluder::enable()
    {
        if (mEnabled)
            return;
        mEnabled = true;
        mSkyCullCallback = new PrecipitationOcclusionUpdater(mDepthTexture);
        mSkyNode->addCullCallback(mSkyCullCallback);
        mCamera->setCullCallback(new DepthCameraUpdater);

        mRootNode->removeChild(mCamera);
        mRootNode->addChild(mCamera);
    }

    void PrecipitationOccluder::disable()
    {
        mEnabled = false;
        mDrawnAt = std::nullopt;
        mSkyNode->removeCullCallback(mSkyCullCallback);
        mCamera->setCullCallback(nullptr);
        mSkyCullCallback = nullptr;

        mRootNode->removeChild(mCamera);
        mRange = std::nullopt;
    }

    void PrecipitationOccluder::updateRange(const osg::Vec3f range)
    {
        assert(range.x() != 0);
        assert(range.y() != 0);
        assert(range.z() != 0);
        const osg::Vec3f margin = { -50, -50, 0 };
        constexpr float coverRange = 3000.f;
        const osg::Vec3f previous = mRange.value_or(osg::Vec3f());
        mRange = range - margin;
        mRange->x() = std::max(mRange->x(), coverRange);
        mRange->y() = std::max(mRange->y(), coverRange);
        if (*mRange != previous)
            mDrawnAt = std::nullopt;
    }
}
