#include "renderingmanager.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include <osg/ClipControl>
#include <osg/ComputeBoundsVisitor>
#include <osg/Group>
#include <osg/Image>
#include <osg/Matrix>
#include <osg/UserDataContainer>
#include <osg/Version>

#include <osgDB/Registry>

#include <osgUtil/IncrementalCompileOperation>
#include <osgUtil/LineSegmentIntersector>

#include <osgViewer/Viewer>

#include <components/nifosg/controller.hpp>
#include <components/nifosg/nifloader.hpp>
#include <components/sptosg/sptloader.hpp>

#include <components/debug/debuglog.hpp>

#include <components/stereo/multiview.hpp>
#include <components/stereo/stereomanager.hpp>

#include <components/resource/imagemanager.hpp>
#include <components/resource/keyframemanager.hpp>
#include <components/resource/resourcesystem.hpp>

#include <components/shader/removedalphafunc.hpp>
#include <components/shader/shadermanager.hpp>

#include <components/settings/values.hpp>
#include <components/fallback/fallback.hpp>

#include <components/sceneutil/cullsafeboundsvisitor.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/drawnfacesintersector.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/material.hpp>
#include <components/sceneutil/occlusionculling.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/rtt.hpp>
#include <components/sceneutil/riggeometry.hpp>
#include <components/sceneutil/shadow.hpp>
#include <components/sceneutil/skeleton.hpp>
#include <components/sceneutil/stateupdater.hpp>
#include <components/sceneutil/texmat.hpp>
#include <components/sceneutil/userdata.hpp>
#include <components/sceneutil/visitor.hpp>
#include <components/sceneutil/workqueue.hpp>
#include <components/sceneutil/writescene.hpp>

#include <components/misc/constants.hpp>

#include <components/terrain/quadtreeworld.hpp>
#include <components/terrain/terraingrid.hpp>
#include <components/terrain/terrainoccluder.hpp>

#include <components/esm3/loadcell.hpp>
#include <components/esm4/loadcell.hpp>

#include <components/debug/debugdraw.hpp>
#include <components/detournavigator/navigator.hpp>
#include <components/detournavigator/navmeshcacheitem.hpp>

#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/groundcoverstore.hpp"
#include "../mwworld/scene.hpp"
#include "../mwworld/weather.hpp"

#include "../mwgui/postprocessorhud.hpp"

#include "../mwmechanics/actorutil.hpp"

#include "../mwbase/environment.hpp"
#include "../mwbase/windowmanager.hpp"
#include "../mwbase/world.hpp"

#include "actorspaths.hpp"
#include "camera.hpp"
#include "characterpreview.hpp"
#include "detailclip.hpp"
#include "effectmanager.hpp"
#include "fogmanager.hpp"
#include "groundcover.hpp"
#include "lampshadows.hpp"
#include "localmap.hpp"
#include "navmesh.hpp"
#include "npcanimation.hpp"
#include "objectpaging.hpp"
#include "materialsort.hpp"
#include "occlusionculling.hpp"
#include "pathgrid.hpp"
#include "postprocessor.hpp"
#include "recastmesh.hpp"
#include "screenshotmanager.hpp"
#include "sky.hpp"
#include "terrainstorage.hpp"
#include "util.hpp"
#include "terrainheightshadows.hpp"
#include "vismask.hpp"
#include "windowlights.hpp"
#include "distantlights.hpp"
#include "water.hpp"

namespace
{
#if !defined(OSGOS_VERSION) || OSGOS_VERSION < 2
    // Geometry::compileGLObjects() binds its element buffers before its own vertex array object, so they would
    // replace the element buffer of the vertex array object the last drawn drawable left bound. OSGoS 2 unbinds it.
    class IncrementalCompileOperationWithoutBoundVertexArray : public osgUtil::IncrementalCompileOperation
    {
    public:
        void operator()(osg::GraphicsContext* context) override
        {
            context->getState()->unbindVertexArrayObject();
            osgUtil::IncrementalCompileOperation::operator()(context);
        }
    };
#else
    using IncrementalCompileOperationWithoutBoundVertexArray = osgUtil::IncrementalCompileOperation;
#endif

    class LightManagerUpdateVisitor : public osg::NodeVisitor
    {
    public:
        LightManagerUpdateVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
            setNodeMaskOverride(~0u);
        }

        void apply(osg::Node& node) override
        {
            if (auto* rtt = dynamic_cast<SceneUtil::RTTNode*>(&node))
            {
                for (const auto& [_, vdd] : rtt->getViewDependentDataMap())
                {
                    traverse(*vdd->mCamera.get());
                }
            }

            traverse(node);
        }

        void apply(osg::Group& node) override
        {
            if (auto* lm = dynamic_cast<SceneUtil::LightManager*>(&node))
            {
                if (mDoThreadUnsafeOps)
                {
                    lm->updateMaxLights(Settings::shaders().mMaxLights);
                    lm->enableClustered(Settings::shaders().mClusteredLighting);
                }

                lm->processChangedSettings(Settings::shaders().mLightRadiusMultiplier,
                    Settings::shaders().mMaximumLightDistance, Settings::shaders().mLightFadeStart);

                return;
            }
            traverse(node);
        }

        void setDoThreadUnsafeOps(bool doThreadUnsafeOps) { mDoThreadUnsafeOps = doThreadUnsafeOps; }

    private:
        bool mDoThreadUnsafeOps = false;
    };

    unsigned int getIndoorShadowCastingMask()
    {
        unsigned int mask = MWRender::Mask_Scene;
        if (Settings::shadows().mActorShadows)
            mask |= MWRender::Mask_Actor;
        if (Settings::shadows().mPlayerShadows)
            mask |= MWRender::Mask_Player | MWRender::Mask_ShadowBody;
        return mask;
    }

    unsigned int getOutdoorShadowCastingMask()
    {
        unsigned int mask = getIndoorShadowCastingMask();
        if (Settings::shadows().mObjectShadows)
            mask |= (MWRender::Mask_Object | MWRender::Mask_Static);
        if (Settings::shadows().mTerrainShadows)
            mask |= MWRender::Mask_Terrain;
        return mask;
    }
}

namespace MWRender
{
    namespace
    {
        // how far an object moves, or turns (degrees), before the static lamp shadows that see it are drawn again
        constexpr float sLampStaticMarkMove = 16.f;
        constexpr double sLampStaticMarkTurn = 10.0;
        // Objects smaller than this (casting radius) are left out. A cup's shadow must go with the cup someone takes; what
        // moves may do so without end (a lantern a mod sways).
        float getSmallestLampStaticChange(RenderingManager::LampStaticChange change)
        {
            switch (change)
            {
                case RenderingManager::LampStaticChange::Loaded:
                    return 24.f;
                case RenderingManager::LampStaticChange::PlacedOrTaken:
                    return 3.f;
                case RenderingManager::LampStaticChange::Moved:
                    return 64.f;
            }
            return 0.f;
        }
    }

    class PreloadCommonAssetsWorkItem : public SceneUtil::WorkItem
    {
    public:
        PreloadCommonAssetsWorkItem(Resource::ResourceSystem* resourceSystem)
            : mResourceSystem(resourceSystem)
        {
        }

        void doWork() override
        {
            try
            {
                for (const VFS::Path::Normalized& v : mModels)
                    mResourceSystem->getSceneManager()->getTemplate(v);
                for (const VFS::Path::Normalized& v : mTextures)
                    mResourceSystem->getImageManager()->getImage(v);
                for (const VFS::Path::Normalized& v : mKeyframes)
                    mResourceSystem->getKeyframeManager()->get(v);
            }
            catch (const std::exception& e)
            {
                Log(Debug::Warning) << "Failed to preload common assets: " << e.what();
            }
        }

        std::vector<VFS::Path::Normalized> mModels;
        std::vector<VFS::Path::Normalized> mTextures;
        std::vector<VFS::Path::Normalized> mKeyframes;

    private:
        Resource::ResourceSystem* mResourceSystem;
    };

    RenderingManager::RenderingManager(osgViewer::Viewer* viewer, osg::ref_ptr<osg::Group> rootNode,
        Resource::ResourceSystem* resourceSystem, const std::shared_ptr<SceneUtil::WorkQueue>& workQueue,
        DetourNavigator::Navigator& navigator, const MWWorld::GroundcoverStore& groundcoverStore,
        SceneUtil::UnrefQueue& unrefQueue)
        : mSkyBlending(Settings::fog().mSkyBlending)
        , mViewer(viewer)
        , mRootNode(rootNode)
        , mResourceSystem(resourceSystem)
        , mWorkQueue(workQueue)
        , mNavigator(navigator)
        , mNightEyeFactor(0.f)
        // TODO: Near clip should not need to be bounded like this, but too small values break OSG shadow calculations
        // CPU-side. See issue: #6072
        , mNearClip(Settings::camera().mNearClip)
        , mViewDistance(Settings::camera().mViewingDistance)
        , mFieldOfViewOverridden(false)
        , mFieldOfViewOverride(0.f)
        , mFieldOfView(Settings::camera().mFieldOfView)
        , mFirstPersonFieldOfView(Settings::camera().mFirstPersonFieldOfView)
        , mGroundCoverStore(groundcoverStore)
    {
        bool reverseZ = SceneUtil::AutoDepth::isReversed();

        SceneUtil::Skeleton::setUpdateLodDistance(Settings::game().mActorAnimationLodDistance);
        SceneUtil::RigGeometry::setHardwareSkinning(Settings::shaders().mHardwareSkinning);

        resourceSystem->getSceneManager()->setParticleSystemMask(MWRender::Mask_ParticleSystem);
        resourceSystem->getSceneManager()->setAutoUseNormalMaps(Settings::shaders().mAutoUseObjectNormalMaps);
        resourceSystem->getSceneManager()->setNormalMapPattern(Settings::shaders().mNormalMapPattern);
        resourceSystem->getSceneManager()->setNormalHeightMapPattern(Settings::shaders().mNormalHeightMapPattern);
        resourceSystem->getSceneManager()->setAutoUseSpecularMaps(Settings::shaders().mAutoUseObjectSpecularMaps);
        resourceSystem->getSceneManager()->setSpecularMapPattern(Settings::shaders().mSpecularMapPattern);
        resourceSystem->getSceneManager()->setConvertAlphaTestToAlphaToCoverage(shouldAddMSAAIntermediateTarget());
        resourceSystem->getSceneManager()->setAdjustCoverageForAlphaTest(
            Settings::shaders().mAdjustCoverageForAlphaTest);

        // Let LightManager choose which backend to use based on our hint.
        // Ultimately dependent on support for various OpenGL extensions.
        osg::ref_ptr<SceneUtil::LightManager> sceneRoot = new SceneUtil::LightManager(
            SceneUtil::LightSettings{
                .mClusteredLighting = Settings::shaders().mClusteredLighting,
                .mMaxLights = Settings::shaders().mMaxLights,
                .mMaximumLightDistance = Settings::shaders().mMaximumLightDistance,
                .mLightFadeStart = Settings::shaders().mLightFadeStart,
                .mLightRadiusMultiplier = Settings::shaders().mLightRadiusMultiplier,
            },
            resourceSystem);

        resourceSystem->getSceneManager()->setSupportsClusteredLighting(sceneRoot->isClusteredSupported());

        // Sync clustered lighting setting so it's more intuitive when viewed in the in-game setting panel
        Settings::shaders().mClusteredLighting.set(sceneRoot->getClusteredLighting());

        sceneRoot->setLightingMask(Mask_Lighting);
        mSceneRoot = sceneRoot;
        sceneRoot->setNodeMask(Mask_Scene);
        sceneRoot->setName("Scene Root");

        mShadowManager = std::make_unique<SceneUtil::ShadowManager>(sceneRoot, mRootNode, getOutdoorShadowCastingMask(),
            getIndoorShadowCastingMask(), Mask_Terrain | Mask_Object | Mask_Static, Settings::shadows(),
            mResourceSystem->getSceneManager()->getShaderManager());
        mShadowManager->setIndoorOcclusionMask(Mask_Scene | Mask_Object | Mask_Static);
        // static lamp shadows: the world but the actors (their tiles shadow them)
        mShadowManager->setLampStaticCasterMask(Mask_Scene | Mask_Object | Mask_Static);
        // the near sun map's cache: the world; people drawn over it every frame
        mShadowManager->setNearCacheMasks(Mask_Scene | Mask_Terrain | Mask_Object | Mask_Static | Mask_Groundcover,
            Mask_Scene | Mask_Actor | Mask_Player | Mask_ShadowBody);
        mLampShadows = std::make_unique<LampShadows>(mRootNode, sceneRoot, mShadowManager.get());

        Shader::ShaderManager::DefineMap globalDefines = Shader::getDefaultDefines();
        mAppliedShadowDefines = mShadowManager->getShadowDefines(Settings::shadows());
        Shader::ShaderManager::DefineMap lightDefines = sceneRoot->getLightDefines();

        for (const auto& [key, value] : mAppliedShadowDefines)
            globalDefines[key] = value;

        globalDefines["forcePPL"] = Settings::shaders().mForcePerPixelLighting ? "1" : "0";
        globalDefines["clamp"] = Settings::shaders().mClampLighting ? "1" : "0";
        globalDefines["preLightEnv"] = Settings::shaders().mApplyLightingToEnvironmentMaps ? "1" : "0";
        globalDefines["classicFalloff"] = Settings::shaders().mClassicFalloff ? "1" : "0";
        const bool exponentialFog = Settings::fog().mExponentialFog;
        globalDefines["radialFog"] = (exponentialFog || Settings::fog().mRadialFog) ? "1" : "0";
        globalDefines["exponentialFog"] = exponentialFog ? "1" : "0";
        globalDefines["skyBlending"] = mSkyBlending ? "1" : "0";
        globalDefines["particlePointLighting"] = Settings::shaders().mParticlePointLighting ? "1" : "0";
        // Set per program by the shader visitor for rigs skinned on the GPU.
        globalDefines["skinned"] = "0";

        for (auto itr = lightDefines.begin(); itr != lightDefines.end(); itr++)
            globalDefines[itr->first] = itr->second;

        // Refactor this at some point - most shaders don't care about these defines
        const float groundcoverDistance = Settings::groundcover().mRenderingDistance;
        globalDefines["groundcoverFadeStart"] = std::to_string(groundcoverDistance * 0.9f);
        globalDefines["groundcoverFadeEnd"] = std::to_string(groundcoverDistance);
        // far cards (local): where they end (only the "groundcovercard" shaders read it)
        globalDefines["groundcoverFarEnd"]
            = std::to_string(std::max(Settings::groundcover().mFarDistance.get(), groundcoverDistance));
        globalDefines["groundcoverStompMode"] = std::to_string(Settings::groundcover().mStompMode);
        globalDefines["groundcoverStompIntensity"] = std::to_string(Settings::groundcover().mStompIntensity);

        globalDefines["reverseZ"] = reverseZ ? "1" : "0";

        // It is unnecessary to stop/start the viewer as no frames are being rendered yet.
        mResourceSystem->getSceneManager()->getShaderManager().setGlobalDefines(globalDefines);

        // Only set up the shadow casting shaders once our global defines have been set
        mShadowManager->setupShaders(mResourceSystem->getSceneManager()->getShaderManager());

        mNavMesh = std::make_unique<NavMesh>(mRootNode, mWorkQueue, Settings::navigator().mEnableNavMeshRender,
            Settings::navigator().mNavMeshRenderMode);
        mActorsPaths = std::make_unique<ActorsPaths>(mRootNode, Settings::navigator().mEnableAgentsPathsRender);
        mRecastMesh = std::make_unique<RecastMesh>(mRootNode, Settings::navigator().mEnableRecastMeshRender);
        mPathgrid = std::make_unique<Pathgrid>(mRootNode);

        mObjects = std::make_unique<Objects>(mResourceSystem, sceneRoot, unrefQueue);

        // A horizon distance lets terrain and water reach beyond the (possibly script-controlled) view distance,
        // which then only limits objects. It needs distant terrain; otherwise nothing could use the extra range.
        if (Settings::terrain().mDistantTerrain && Settings::camera().mHorizonDistance > 0.f)
        {
            mHorizonDistance = Settings::camera().mHorizonDistance;
            mDetailClip = new DetailClip;
            sceneRoot->addChild(mDetailClip->getNode());
            mObjects->setDetailClip(mDetailClip);
            Log(Debug::Info) << "Horizon distance " << mHorizonDistance << ": view distance limits objects only";
        }

        if (getenv("OPENMW_DONT_PRECOMPILE") == nullptr)
        {
            mViewer->setIncrementalCompileOperation(new IncrementalCompileOperationWithoutBoundVertexArray);
            mViewer->getIncrementalCompileOperation()->setTargetFrameRate(Settings::cells().mTargetFramerate);
        }

        mDebugDraw = new Debug::DebugDrawer(mResourceSystem->getSceneManager()->getShaderManager());
        mDebugDraw->setNodeMask(Mask_Debug);
        sceneRoot->addChild(mDebugDraw);

        mResourceSystem->getSceneManager()->setIncrementalCompileOperation(mViewer->getIncrementalCompileOperation());

        mEffectManager = std::make_unique<EffectManager>(sceneRoot, mResourceSystem);

        const std::string& normalMapPattern = Settings::shaders().mNormalMapPattern;
        const std::string& heightMapPattern = Settings::shaders().mNormalHeightMapPattern;
        const std::string& specularMapPattern = Settings::shaders().mTerrainSpecularMapPattern;
        const bool useTerrainNormalMaps = Settings::shaders().mAutoUseTerrainNormalMaps;
        const bool useTerrainSpecularMaps = Settings::shaders().mAutoUseTerrainSpecularMaps;

        mTerrainStorage = std::make_unique<TerrainStorage>(mResourceSystem, normalMapPattern, heightMapPattern,
            useTerrainNormalMaps, specularMapPattern, useTerrainSpecularMaps);

        WorldspaceChunkMgr& chunkMgr = getWorldspaceChunkMgr(ESM::Cell::sDefaultWorldspaceId);
        mTerrain = chunkMgr.mTerrain.get();
        mGroundcover = chunkMgr.mGroundcover.get();
        mObjectPaging = chunkMgr.mObjectPaging.get();
        mLandmarkPaging = chunkMgr.mLandmarkPaging.get();

        if (Settings::camera().mOcclusionCulling)
        {
            const int bufW = Settings::camera().mOcclusionBufferWidth;
            const int bufH = Settings::camera().mOcclusionBufferHeight;
            mOcclusionCuller = new SceneUtil::OcclusionCuller(bufW, bufH);
            mOcclusionCuller->setMeshBuildBudget(
                static_cast<unsigned int>(Settings::camera().mOcclusionOccluderBuildsPerFrame.get()));

            const float cellWorldSize = Constants::CellSizeInUnits;
            mTerrainOccluder = std::make_unique<Terrain::TerrainOccluder>(mTerrainStorage.get(), cellWorldSize);
            mTerrainOccluder->setWorldspace(ESM::Cell::sDefaultWorldspaceId);
            mTerrainOccluder->setLodLevel(Settings::camera().mOcclusionTerrainLod);

            const int radius = Settings::camera().mOcclusionTerrainRadius;
            const bool enableTerrain = Settings::camera().mOcclusionCullingTerrain;
            const bool debugOverlay = Settings::camera().mOcclusionDebugOverlay;
            const bool debugMessages = Settings::camera().mOcclusionDebugMessages;
            const bool enableInteriors = Settings::camera().mOcclusionCullingInteriors;
            const unsigned int maxTriangles = static_cast<unsigned int>(Settings::camera().mOcclusionMaxTriangles);
            mSceneOcclusionCallback = new SceneOcclusionCallback(
                mOcclusionCuller, mTerrainOccluder.get(), radius, enableTerrain, debugOverlay, debugMessages,
                enableInteriors);
            sceneRoot->addCullCallback(mSceneOcclusionCallback);

            const float occluderMinRadius = Settings::camera().mOcclusionOccluderMinRadius;
            const float occluderMaxRadius = Settings::camera().mOcclusionOccluderMaxRadius;
            const float occluderShrinkFactor = Settings::camera().mOcclusionOccluderShrinkFactor;
            const int occluderMeshRes = Settings::camera().mOcclusionOccluderMeshResolution;
            const int occluderMaxMeshRes = Settings::camera().mOcclusionOccluderMaxMeshResolution;
            const float occluderInsideThreshold = Settings::camera().mOcclusionOccluderInsideThreshold;
            const float occluderMaxDistance = Settings::camera().mOcclusionOccluderMaxDistance;
            const bool enableStatics = Settings::camera().mOcclusionCullingStatics;
            mObjects->setOcclusionCuller(mOcclusionCuller, occluderMinRadius, occluderMaxRadius, occluderShrinkFactor,
                occluderMeshRes, occluderMaxMeshRes, occluderInsideThreshold, occluderMaxDistance, enableStatics,
                maxTriangles);
            if (mObjectPaging)
                mObjectPaging->setOcclusionCuller(mOcclusionCuller, maxTriangles);
        }

        mStateUpdater = new SceneUtil::StateUpdater();
        sceneRoot->addUpdateCallback(mStateUpdater);

        mSharedUniformStateUpdater = new SceneUtil::SharedUniformStateUpdater(Settings::fog().mSkyBlendingStart);
        rootNode->addUpdateCallback(mSharedUniformStateUpdater);

        mPerViewUniformStateUpdater = new SceneUtil::PerViewUniformStateUpdater(mResourceSystem->getSceneManager(),
            mResourceSystem->getSceneManager()->getShaderManager().reserveGlobalTextureUnits(
                Shader::ShaderManager::Slot::OpaqueDepthTexture),
            mResourceSystem->getSceneManager()->getShaderManager().reserveGlobalTextureUnits(
                Shader::ShaderManager::Slot::OpaqueColorTexture));
        rootNode->addCullCallback(mPerViewUniformStateUpdater);
        rootNode->addCullCallback(new SortByMaterial);

        mPostProcessor = new PostProcessor(*this, viewer, mRootNode, resourceSystem->getVFS());
        resourceSystem->getSceneManager()->setOpaqueDepthTex(
            mPostProcessor->getTexture(PostProcessor::Tex_OpaqueDepth, 0),
            mPostProcessor->getTexture(PostProcessor::Tex_OpaqueDepth, 1));
        resourceSystem->getSceneManager()->setOpaqueColorTex(
            mPostProcessor->getTexture(PostProcessor::Tex_OpaqueColor, 0),
            mPostProcessor->getTexture(PostProcessor::Tex_OpaqueColor, 1));
        resourceSystem->getSceneManager()->setSupportsNormalsRT(mPostProcessor->getSupportsNormalsRT());
        resourceSystem->getSceneManager()->setWeatherParticleOcclusion(Settings::shaders().mWeatherParticleOcclusion);

        // water goes after terrain for correct waterculling order
        mWater = std::make_unique<Water>(
            sceneRoot->getParent(0), sceneRoot, mResourceSystem, mViewer->getIncrementalCompileOperation());
        mPostProcessor->setupTransparentBin(mWater.get());

        mCamera = std::make_unique<Camera>(mViewer->getCamera());

        mScreenshotManager = std::make_unique<ScreenshotManager>(viewer);

        mViewer->setLightingMode(osgViewer::View::NO_LIGHT);

        mSunLight = std::make_shared<SceneUtil::Light>();
        mSunLight->setDiffuse(osg::Vec4f(0, 0, 0, 1));
        mSunLight->setAmbient(osg::Vec4f(0, 0, 0, 1));
        mSunLight->setSpecular(osg::Vec4f(0, 0, 0, 0));
        mSunLight->setConstantAttenuation(1.f);
        sceneRoot->setSunlight(mSunLight);

        sceneRoot->getOrCreateStateSet()->setMode(GL_CULL_FACE, osg::StateAttribute::ON);
        sceneRoot->getOrCreateStateSet()->setMode(GL_NORMALIZE, osg::StateAttribute::ON);
        osg::ref_ptr<SceneUtil::Material> defaultMat(new SceneUtil::Material);
        defaultMat->updateStateSet(sceneRoot->getOrCreateStateSet());
        sceneRoot->getOrCreateStateSet()->setAttribute(defaultMat);
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("distortionStrength", 0.f));
        // Terrain blending: on in the main view; the reflection and local map cameras turn it off (their own views
        // have no copy of their depth)
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("terrainBlend", 1.f));
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("alpha", 1.f));
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("actorFade", 1.f));
        // local (horizon63): actors set their own (Animation::updateWetness); everything else is dry
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("actorWetness", 0.f));
        // local: dirt and blood, likewise (Animation::updateGrime)
        sceneRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("actorGrime", osg::Vec4f()));
        sceneRoot->getOrCreateStateSet()->addUniform(
            new osg::Uniform("actorGrimeColor", osg::Vec4f(0.56f, 0.49f, 0.39f, 0.f)));
        {
            osg::ref_ptr<osg::Uniform> feet = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorFeet", 2);
            feet->setElement(0, osg::Vec4f());
            feet->setElement(1, osg::Vec4f());
            sceneRoot->getOrCreateStateSet()->addUniform(feet);
        }
        {
            osg::ref_ptr<osg::Uniform> wounds = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorWounds", 6);
            osg::ref_ptr<osg::Uniform> colors = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorWoundColors", 6);
            for (unsigned int i = 0; i < 6; ++i)
            {
                wounds->setElement(i, osg::Vec4f());
                colors->setElement(i, osg::Vec4f());
            }
            sceneRoot->getOrCreateStateSet()->addUniform(wounds);
            sceneRoot->getOrCreateStateSet()->addUniform(colors);
        }
        sceneRoot->getOrCreateStateSet()->addUniform(
            new osg::Uniform("lampBounce", Settings::shaders().mLampBounceLight.get()));

        resourceSystem->getSceneManager()->setUpNormalsRTForStateSet(sceneRoot->getOrCreateStateSet(), true);

        mFog = std::make_unique<FogManager>();

        mSky = std::make_unique<SkyManager>(
            sceneRoot, mRootNode, mViewer->getCamera(), resourceSystem->getSceneManager(), mSkyBlending);
        mPostProcessor->setRainOcclusionTexture(mSky->getPrecipitationOccluder().getDepthTexture());
        if (mSkyBlending)
        {
            int skyTextureUnit = mResourceSystem->getSceneManager()->getShaderManager().reserveGlobalTextureUnits(
                Shader::ShaderManager::Slot::SkyTexture);
            mPerViewUniformStateUpdater->enableSkyRTT(skyTextureUnit, mSky->getSkyRTT());
        }

        if (Settings::shadows().mEnableShadows && Settings::shadows().mDistantTerrainShadows)
            mHeightShadows = std::make_unique<TerrainHeightShadows>(mSharedUniformStateUpdater.get(),
                mResourceSystem->getSceneManager()->getShaderManager().reserveGlobalTextureUnits(
                    Shader::ShaderManager::Slot::HeightShadowMap),
                mWorkQueue.get(), mTerrainStorage.get(), sceneRoot);

        osg::Camera::CullingMode cullingMode = osg::Camera::DEFAULT_CULLING | osg::Camera::FAR_PLANE_CULLING;

        if (!Settings::camera().mSmallFeatureCulling)
            cullingMode &= ~(osg::CullStack::SMALL_FEATURE_CULLING);
        else
        {
            mViewer->getCamera()->setSmallFeatureCullingPixelSize(Settings::camera().mSmallFeatureCullingPixelSize);
            cullingMode |= osg::CullStack::SMALL_FEATURE_CULLING;
        }

        mViewer->getCamera()->setComputeNearFarMode(osg::Camera::DO_NOT_COMPUTE_NEAR_FAR);
        mViewer->getCamera()->setCullingMode(cullingMode);
        mViewer->getCamera()->setName(Constants::SceneCamera);
        SceneUtil::RigGeometry::installPreUpload(*mViewer->getCamera());

        auto mask = ~(Mask_UpdateVisitor | Mask_SimpleWater);
        MWBase::Environment::get().getWindowManager()->setCullMask(mask);
        NifOsg::Loader::setHiddenNodeMask(Mask_UpdateVisitor);
        NifOsg::Loader::setIntersectionDisabledNodeMask(Mask_Effect);
        NifOsg::Loader::setSoftEffectEnabled(Settings::shaders().mSoftParticles);
        SptOsg::Loader::setBillboardNodeMask(Mask_Billboard);

        mStateUpdater->setFogEnd(mViewDistance);

        // Hopefully, anything genuinely requiring the default alpha func of GL_ALWAYS explicitly sets it
        mViewer->getSceneData()->getOrCreateStateSet()->setAttribute(Shader::RemovedAlphaFunc::getInstance(GL_ALWAYS));
        // The transparent renderbin sets alpha testing on because that was faster on old GPUs. It's now slower and
        // breaks things.
        mRootNode->getOrCreateStateSet()->setMode(GL_ALPHA_TEST, osg::StateAttribute::OFF);

        if (reverseZ)
        {
            osg::ref_ptr<osg::ClipControl> clipcontrol
                = new osg::ClipControl(osg::ClipControl::LOWER_LEFT, osg::ClipControl::ZERO_TO_ONE);
            mRootNode->getOrCreateStateSet()->setAttributeAndModes(new SceneUtil::AutoDepth, osg::StateAttribute::ON);
            mRootNode->getOrCreateStateSet()->setAttributeAndModes(clipcontrol, osg::StateAttribute::ON);
        }

        SceneUtil::initTexMatForStateSet(*mViewer->getSceneData()->getOrCreateStateSet());

        mRootNode->getOrCreateStateSet()->setMode(
            GL_LIGHTING, osg::StateAttribute::OFF | osg::StateAttribute::PROTECTED | osg::StateAttribute::OVERRIDE);

        SceneUtil::setCameraClearDepth(mViewer->getCamera());

        updateProjectionMatrix();

        mViewer->getCamera()->setClearMask(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }

    RenderingManager::~RenderingManager()
    {
        mHeightShadows = nullptr;
        // let background loading thread finish before we delete anything else
        mWorkQueue = nullptr;
    }

    osgUtil::IncrementalCompileOperation* RenderingManager::getIncrementalCompileOperation()
    {
        return mViewer->getIncrementalCompileOperation();
    }

    MWRender::Objects& RenderingManager::getObjects()
    {
        return *mObjects.get();
    }

    Resource::ResourceSystem* RenderingManager::getResourceSystem()
    {
        return mResourceSystem;
    }

    std::unique_ptr<InventoryPreview> RenderingManager::createInventoryPreview(
        const MWWorld::Ptr& character, bool upright)
    {
        return std::make_unique<InventoryPreview>(mRootNode, mResourceSystem, character, upright);
    }

    std::unique_ptr<RaceSelectionPreview> RenderingManager::createRaceSelectionPreview()
    {
        return std::make_unique<RaceSelectionPreview>(mRootNode, mResourceSystem);
    }

    std::unique_ptr<LocalMap> RenderingManager::createLocalMap()
    {
        return std::make_unique<LocalMap>(mRootNode);
    }

    const std::shared_ptr<SceneUtil::WorkQueue>& RenderingManager::getWorkQueue() const
    {
        return mWorkQueue;
    }

    Terrain::World* RenderingManager::getTerrain()
    {
        return mTerrain;
    }

    void RenderingManager::preloadCommonAssets(const MWWorld::WeatherStore& weathers)
    {
        auto workItem = std::make_shared<PreloadCommonAssetsWorkItem>(mResourceSystem);
        for (const MWWorld::Weather* weather : weathers)
        {
            if (!weather->mParticleEffect.empty())
                workItem->mModels.push_back(weather->mParticleEffect);
        }
        mSky->listAssetsToPreload(workItem->mModels, workItem->mTextures);
        mWater->listAssetsToPreload(workItem->mTextures);

        workItem->mModels.push_back(Settings::models().mXbaseanim);
        workItem->mModels.push_back(Settings::models().mXbaseanim1st);
        workItem->mModels.push_back(Settings::models().mXbaseanimfemale);
        workItem->mModels.push_back(Settings::models().mXargonianswimkna);

        workItem->mKeyframes.push_back(Settings::models().mXbaseanimkf);
        workItem->mKeyframes.push_back(Settings::models().mXbaseanim1stkf);
        workItem->mKeyframes.push_back(Settings::models().mXbaseanimfemalekf);
        workItem->mKeyframes.push_back(Settings::models().mXargonianswimknakf);

        workItem->mTextures.emplace_back("textures/_land_default.dds");

        mWorkQueue->addWorkItem(std::move(workItem));
    }

    double RenderingManager::getReferenceTime() const
    {
        return mViewer->getFrameStamp()->getReferenceTime();
    }

    SceneUtil::LightManager* RenderingManager::getLightRoot()
    {
        return mSceneRoot.get();
    }

    void RenderingManager::setNightEyeFactor(float factor)
    {
        if (factor != mNightEyeFactor)
        {
            mNightEyeFactor = factor;
            updateAmbient();
        }
    }

    void RenderingManager::setAmbientColour(const osg::Vec4f& colour)
    {
        mAmbientColor = colour;
        updateAmbient();
    }

    int RenderingManager::skyGetMasserPhase() const
    {
        return mSky->getMasserPhase();
    }

    int RenderingManager::skyGetSecundaPhase() const
    {
        return mSky->getSecundaPhase();
    }

    void RenderingManager::skySetMoonColour(bool red)
    {
        mSky->setMoonColour(red);
    }

    void RenderingManager::configureAmbient(const MWWorld::Cell& cell)
    {
        bool isInterior = !cell.isExterior() && !cell.isQuasiExterior();
        bool needsAdjusting = false;
        needsAdjusting = isInterior && (!Settings::shaders().mClassicFalloff || Settings::shaders().mClusteredLighting);

        osg::Vec4f ambient = SceneUtil::colourFromRGB(cell.getMood().mAmbiantColor);
        if (isInterior)
        {
            const float strength = Settings::shaders().mInteriorAmbientStrength;
            ambient = osg::Vec4f(ambient.r() * strength, ambient.g() * strength, ambient.b() * strength, ambient.a());
        }

        if (needsAdjusting)
        {
            constexpr float pR = 0.2126f;
            constexpr float pG = 0.7152f;
            constexpr float pB = 0.0722f;

            // we already work in linear RGB so no conversions are needed for the luminosity function
            float relativeLuminance = pR * ambient.r() + pG * ambient.g() + pB * ambient.b();
            const float minimumAmbientLuminance = Settings::shaders().mMinimumInteriorBrightness;
            if (relativeLuminance < minimumAmbientLuminance)
            {
                // brighten ambient so it reaches the minimum threshold but no more, we want to mess with content data
                // as least we can
                if (ambient.r() == 0.f && ambient.g() == 0.f && ambient.b() == 0.f)
                    ambient = osg::Vec4(
                        minimumAmbientLuminance, minimumAmbientLuminance, minimumAmbientLuminance, ambient.a());
                else
                    ambient *= minimumAmbientLuminance / relativeLuminance;
            }
        }

        setAmbientColour(ambient);

        osg::Vec4f diffuse = SceneUtil::colourFromRGB(cell.getMood().mDirectionalColor);
        if (isInterior)
        {
            const float strength = Settings::shaders().mInteriorSunStrength;
            diffuse = osg::Vec4f(diffuse.r() * strength, diffuse.g() * strength, diffuse.b() * strength, diffuse.a());
        }

        setSunColour(diffuse, diffuse, 0.f);
        // This is total nonsense but it's what Morrowind uses
        static const osg::Vec4f interiorSunPos
            = osg::Vec4f(-1.f, osg::DegreesToRadians(45.f), osg::DegreesToRadians(45.f), 0.f);
        mPostProcessor->getStateUpdater()->setSunPos(interiorSunPos, false);
        mPostProcessor->getStateUpdater()->setSunVec(-interiorSunPos);
        mSunLight->setPosition(interiorSunPos);
    }

    void RenderingManager::setSunColour(const osg::Vec4f& diffuse, const osg::Vec4f& specular, float sunVis)
    {
        // need to wrap this in a StateUpdater?
        mSunLight->setDiffuse(diffuse);
        mSunLight->setSpecular(osg::Vec4f(specular.x(), specular.y(), specular.z(), specular.w() * sunVis));

        mPostProcessor->getStateUpdater()->setSunColor(diffuse);
        mPostProcessor->getStateUpdater()->setSunVis(sunVis);
    }

    const osg::Vec4f& RenderingManager::getSunLightPosition() const
    {
        return mSunLight->getPosition();
    }

    void RenderingManager::setSunDirection(const osg::Vec3f& direction)
    {
        osg::Vec3f position = -direction;

        // This is based on the exterior sun orbit and won't make sense for interiors, see WeatherManager::update
        position.z() = 400.f - std::abs(position.x());

        // The sun is not always synchronized with the sunlight because reasons
        const osg::Vec3f sunlightPos = Settings::shaders().mMatchSunlightToSun ? position : -direction;
        // need to wrap this in a StateUpdater?
        mSunLight->setPosition(osg::Vec4f(sunlightPos, 0.f));

        mSky->setSunDirection(position);

        mPostProcessor->getStateUpdater()->setSunPos(osg::Vec4f(position, 0.f), mNight);
        mPostProcessor->getStateUpdater()->setSunVec(osg::Vec4f(-sunlightPos, 0.f));
    }

    void RenderingManager::addCell(const MWWorld::CellStore* store)
    {
        mPathgrid->addCell(store);

        mWater->changeCell(store);

        if (store->getCell()->isExterior())
        {
            enableTerrain(true, store->getCell()->getWorldSpace());
            mTerrain->loadCell(store->getCell()->getGridX(), store->getCell()->getGridY());
        }

        if (mSceneOcclusionCallback)
        {
            const bool isInterior = !store->getCell()->isExterior() && !store->getCell()->isQuasiExterior();
            const bool isQuasiExterior = store->getCell()->isQuasiExterior();
            mSceneOcclusionCallback->setCellType(isInterior, isQuasiExterior);
        }
    }
    void RenderingManager::removeCell(const MWWorld::CellStore* store)
    {
        std::erase_if(mLampStaticMarks, [&](const auto& mark) { return mark.second.mCell == store; });
        mPathgrid->removeCell(store);
        mActorsPaths->removeCell(store);
        mObjects->removeCell(store);

        if (store->getCell()->isExterior())
        {
            getWorldspaceChunkMgr(store->getCell()->getWorldSpace())
                .mTerrain->unloadCell(store->getCell()->getGridX(), store->getCell()->getGridY());
        }

        mWater->removeCell(store);
    }

    void RenderingManager::enableTerrain(bool enable, ESM::RefId worldspace)
    {
        mTerrainEnabled = enable;
        if (!enable)
            mWater->setCullCallback(nullptr);
        else
        {
            mTerrainWorldspace = worldspace;
            WorldspaceChunkMgr& newChunks = getWorldspaceChunkMgr(worldspace);
            if (newChunks.mTerrain.get() != mTerrain)
            {
                mTerrain->enable(false);
                mTerrain = newChunks.mTerrain.get();
                mGroundcover = newChunks.mGroundcover.get();
                mObjectPaging = newChunks.mObjectPaging.get();
                mLandmarkPaging = newChunks.mLandmarkPaging.get();
                if (mDetailClip && mObjectPaging)
                    mObjectPaging->setDetailClip(mDetailClip, 0, mObjectPagingMaxLod);
            }
        }
        mTerrain->enable(enable);
    }

    void RenderingManager::setSkyEnabled(bool enabled)
    {
        mSky->setEnabled(enabled);
        // Weather repeats this every indoor frame; the shadow defines change only at the door (indoor shadow occlusion).
        const bool wasIndoors = mShadowManager->isIndoorMode();
        // out of a door at night: the lamp mode first, so the shaders change once
        const bool wasOutdoorLamps = mShadowManager->getOutdoorLampShadows();
        mShadowManager->setOutdoorLampShadows(enabled && outdoorLampShadowsWanted());
        if (enabled)
            mShadowManager->enableOutdoorMode();
        else
            mShadowManager->enableIndoorMode(Settings::shadows());
        if (wasIndoors == enabled || wasOutdoorLamps != mShadowManager->getOutdoorLampShadows())
            applyShadowDefines(true);
        updateLampShadowsEnabled();
        mPostProcessor->getStateUpdater()->setIsInterior(!enabled);
    }

    bool RenderingManager::outdoorLampShadowsWanted() const
    {
        // from nightfall (sunset over) to sunrise, the weather's own dark hours
        static const float sunrise = Fallback::Map::getFloat("Weather_Sunrise_Time");
        static const float nightStart
            = Fallback::Map::getFloat("Weather_Sunset_Time") + Fallback::Map::getFloat("Weather_Sunset_Duration");
        const float hour = MWBase::Environment::get().getWorld()->getTimeStamp().getHour();
        return Settings::shadows().mOutdoorLampShadows && Settings::shadows().mEnableShadows
            && (hour < sunrise || hour > nightStart);
    }

    void RenderingManager::updateLampShadowsEnabled()
    {
        // only while the shadow technique draws the tiles
        const auto& shadows = Settings::shadows();
        const bool indoorLamps = shadows.mEnableShadows && shadows.mEnableIndoorShadows && shadows.mIndoorLampShadows;
        mLampShadows->setEnabled(mSky->isEnabled() ? mShadowManager->getOutdoorLampShadows() : indoorLamps);
    }

    void RenderingManager::applyShadowDefines(bool stopThreading)
    {
        Shader::ShaderManager::DefineMap shadowDefines = mShadowManager->getShadowDefines(Settings::shadows());
        if (mAppliedShadowDefines == shadowDefines)
            return;
        // The draw thread must not use the shaders while their sources change.
        if (stopThreading)
            mViewer->stopThreading();
        auto defines = mResourceSystem->getSceneManager()->getShaderManager().getGlobalDefines();
        for (const auto& [key, value] : mAppliedShadowDefines)
            defines.erase(key);
        for (const auto& [key, value] : shadowDefines)
            defines[key] = value;
        mResourceSystem->getSceneManager()->getShaderManager().setGlobalDefines(defines);
        mAppliedShadowDefines = std::move(shadowDefines);
        if (stopThreading)
            mViewer->startThreading();
    }

    bool RenderingManager::toggleBorders()
    {
        bool borders = !mTerrain->getBordersVisible();
        mTerrain->setBordersVisible(borders);
        return borders;
    }

    bool RenderingManager::toggleRenderMode(RenderMode mode)
    {
        if (mode == Render_CollisionDebug || mode == Render_Pathgrid)
            return mPathgrid->toggleRenderMode(mode);
        else if (mode == Render_Wireframe)
        {
            bool wireframe = !mStateUpdater->getWireframe();
            mStateUpdater->setWireframe(wireframe);
            return wireframe;
        }
        else if (mode == Render_Water)
        {
            const bool enabled = mWater->toggle();
            mStateUpdater->setWaterEnabled(mWater->isVisible());
            return enabled;
        }
        else if (mode == Render_Scene)
        {
            const auto wm = MWBase::Environment::get().getWindowManager();
            unsigned int mask = wm->getCullMask();
            bool enabled = !(mask & sToggleWorldMask);
            if (enabled)
                mask |= sToggleWorldMask;
            else
                mask &= ~sToggleWorldMask;
            mWater->showWorld(enabled);
            wm->setCullMask(mask);
            return enabled;
        }
        else if (mode == Render_NavMesh)
        {
            return mNavMesh->toggle();
        }
        else if (mode == Render_ActorsPaths)
        {
            return mActorsPaths->toggle();
        }
        else if (mode == Render_RecastMesh)
        {
            return mRecastMesh->toggle();
        }
        else if (mode == Render_OcclusionDebug)
        {
            mOcclusionDebug = !mOcclusionDebug;
            return mOcclusionDebug;
        }
        return false;
    }

    void RenderingManager::configureFog(const MWWorld::Cell& cell)
    {
        mFog->configure(getFarClipDistance(), cell);
    }

    void RenderingManager::configureFog(
        float fogDepth, float underwaterFog, float dlFactor, float dlOffset, const osg::Vec4f& color)
    {
        mFog->configure(getFarClipDistance(), fogDepth, underwaterFog, dlFactor, dlOffset, color);
    }

    SkyManager* RenderingManager::getSkyManager()
    {
        return mSky.get();
    }

    void RenderingManager::update(float dt, bool paused)
    {
        WindowLights::update();
        DistantLights::update(MWBase::Environment::get().getWorld()->getTimeStamp().getHour());
        reportStats();

        mResourceSystem->getSceneManager()->getShaderManager().update(*mViewer);

        mWater->setRainIntensity(mSky->getRainRipplesEnabled() ? mSky->getPrecipitationAlpha() : 0.f);

        mWater->update(dt, paused);

        // Outdoor lamp shadows follow the night; the shaders change with them, so only on a change.
        const bool outdoorLamps = mSky->isEnabled() && outdoorLampShadowsWanted();
        if (outdoorLamps != mShadowManager->getOutdoorLampShadows())
        {
            mShadowManager->setOutdoorLampShadows(outdoorLamps);
            applyShadowDefines(true);
        }
        updateLampShadowsEnabled();

        if (mPlayerShadowBody && mPlayerAnimation)
            mPlayerShadowBody->followAsShadow(*mPlayerAnimation, paused ? 0.f : dt);

        if (mHeightShadows && mPlayerAnimation)
        {
            const osg::Vec4f& sun = mSunLight->getPosition();
            mHeightShadows->update(mPlayerAnimation->getPtr().getRefData().getPosition().asVec3(),
                osg::Vec3f(sun.x(), sun.y(), sun.z()), mTerrainEnabled, mTerrainWorldspace);
        }

        if (!paused)
        {
            mEffectManager->update(dt);
            mSky->update(dt);

            const MWWorld::Ptr& player = mPlayerAnimation->getPtr();
            osg::Vec3f playerPos(player.getRefData().getPosition().asVec3());

            float windSpeed = mSky->getBaseWindSpeed();
            mSharedUniformStateUpdater->setWindSpeed(windSpeed);
            // Breezify's trees are built at storm strength: still air (fog, snow: wind 0) moves them 0.35 of it,
            // clear weather (0.1) half, rain (0.3) 0.8, thunderstorms and stronger (0.5+) all of it.
            // QA: OPENMW_WIND_BONE_SCALE=<fraction> holds it fixed.
            static const char* const fixedWindScale = std::getenv("OPENMW_WIND_BONE_SCALE");
            NifOsg::KeyframeController::setWindScale(fixedWindScale != nullptr
                    ? static_cast<float>(std::atof(fixedWindScale))
                    : std::clamp(0.35f + 1.5f * windSpeed, 0.f, 1.f));
            mSharedUniformStateUpdater->setPlayerPos(playerPos);
        }

        updateNavMesh();
        updateRecastMesh();

        if (mUpdateProjectionMatrix)
        {
            mUpdateProjectionMatrix = false;
            updateProjectionMatrix();
        }
        mCamera->setWaterLevel(mWater->isVisible() ? std::optional<float>(mWater->getHeight()) : std::nullopt);
        mCamera->update(dt, paused);

        float fogStart = mFog->getFogStart(false);
        float fogEnd = mFog->getFogEnd(false);
        osg::Vec4f fogColor = mFog->getFogColor(false);

        float fogUnderwaterStart = mFog->getFogStart(true);
        float fogUnderwaterEnd = mFog->getFogEnd(true);
        osg::Vec4f fogUnderwaterColor = mFog->getFogColor(true);

        bool isUnderwater = mWater->isUnderwater(mCamera->getPosition());

        mStateUpdater->setFogColor(fogColor);
        mStateUpdater->setFogStart(fogStart);
        mStateUpdater->setFogEnd(fogEnd);
        // With a horizon beyond the fog, fully fogged terrain would otherwise show as flat fog-coloured shapes
        // against the sky until the usual sky blending band near the far clip; blend it from the fog end instead.
        if (mDetailClip)
            mSharedUniformStateUpdater->setSkyBlendingLimit(
                mSky->isEnabled() ? fogEnd : std::numeric_limits<float>::max());
        mStateUpdater->setUnderwaterFogStart(fogUnderwaterStart);
        mStateUpdater->setUnderwaterFogEnd(fogUnderwaterEnd);
        mStateUpdater->setUnderwaterFogColor(fogUnderwaterColor);

        mViewer->getCamera()->setClearColor(isUnderwater ? fogUnderwaterColor : fogColor);

        auto world = MWBase::Environment::get().getWorld();
        const auto& stateUpdater = mPostProcessor->getStateUpdater();

        stateUpdater->setFogRange(fogStart, fogEnd);
        stateUpdater->setNearFar(mNearClip, getFarClipDistance());
        stateUpdater->setDetailFar(mViewDistance);
        stateUpdater->setIsUnderwater(isUnderwater);
        stateUpdater->setFogColor(fogColor);
        stateUpdater->setGameHour(world->getTimeStamp().getHour());
        stateUpdater->setWeatherId(world->getCurrentWeatherScriptId());
        stateUpdater->setNextWeatherId(world->getNextWeatherScriptId());
        stateUpdater->setWeatherTransition(world->getWeatherTransition());
        stateUpdater->setWindSpeed(world->getWindSpeed());
        const float wetness = world->getWetness();
        mSky->setWetness(wetness);
        stateUpdater->setWetness(wetness);
        const PrecipitationOccluder& cover = mSky->getPrecipitationOccluder();
        stateUpdater->setRainOcclusion(cover.isActive(), cover.getDepthSpaceMatrix());
        mWater->setRainCover(cover.getDepthTexture(), cover.getDepthSpaceMatrix(), cover.isActive());
        static const bool coverQA = std::getenv("OPENMW_RAIN_COVER_QA") != nullptr; // logs the cover map's placement
        if (coverQA)
        {
            static int frames = 0;
            if (++frames % 120 == 0)
            {
                const osg::Matrixf m = cover.getDepthSpaceMatrix();
                const osg::Vec3f eye = mCamera->getPosition();
                const osg::Vec3f ground = eye - osg::Vec3f(0, 0, 170);
                const osg::Vec3f a = ground * m;
                const osg::Vec3f b = (ground + osg::Vec3f(0, 0, 1)) * m;
                Log(Debug::Info) << "RAIN_COVER active=" << cover.isActive() << " wetness=" << wetness << " eye=" << eye.x()
                                 << "," << eye.y() << "," << eye.z() << " groundNdc=" << a.x() << "," << a.y() << ","
                                 << a.z() << " perUnitNdc=" << (a.z() - b.z());
            }
        }
        stateUpdater->setSkyColor(mSky->getSkyColor());
        mPostProcessor->setUnderwaterFlag(isUnderwater);
    }

    void RenderingManager::updatePlayerPtr(const MWWorld::Ptr& ptr)
    {
        if (mPlayerAnimation.get())
        {
            setupPlayer(ptr);
            mPlayerAnimation->updatePtr(ptr);
            if (mPlayerShadowBody)
                mPlayerShadowBody->updatePtr(ptr);
        }
        mCamera->attachTo(ptr);
    }

    void RenderingManager::removePlayer(const MWWorld::Ptr& player)
    {
        mWater->removeEmitter(player);
    }

    void RenderingManager::markLampStaticChange(const MWWorld::Ptr& ptr, LampStaticChange change)
    {
        // actors are not in the static maps (the lamps' tiles draw them each frame)
        if (!mShadowManager || ptr.isEmpty() || ptr.getClass().isActor())
            return;
        SceneUtil::PositionAttitudeTransform* node = ptr.getRefData().getBaseNode();
        if (!node)
            return;
        // What it casts with: not its particles and effects (a weather mod's mist, spawned and removed over and over,
        // casts nothing).
        osg::ComputeBoundsVisitor casting;
        casting.setTraversalMask(~(Mask_ParticleSystem | Mask_Effect));
        node->accept(casting);
        if (!casting.getBoundingBox().valid())
            return;
        const osg::BoundingSphere bound(casting.getBoundingBox());
        if (bound.radius() < getSmallestLampStaticChange(change))
            return;
        // A boat that bobs moves a little every frame: its shadows are redrawn only once it has moved or turned clearly
        // away from where they were last drawn (a door opening, a cart pushed).
        auto [mark, added] = mLampStaticMarks.try_emplace(ptr.getBase(), LampStaticMark{ ptr.getCell(), bound, node->getAttitude() });
        const bool moved = change == LampStaticChange::Moved;
        if (!added && moved)
        {
            const double turned = 2.0
                * std::acos(std::min(1.0, std::abs(mark->second.mAttitude.asVec4() * node->getAttitude().asVec4())));
            if ((mark->second.mBound.center() - bound.center()).length2() < sLampStaticMarkMove * sLampStaticMarkMove
                && turned < osg::DegreesToRadians(sLampStaticMarkTurn))
                return;
        }
        if (!added)
            mShadowManager->markLampStaticChange(mark->second.mBound);
        mShadowManager->markLampStaticChange(bound);
        mark->second = LampStaticMark{ ptr.getCell(), bound, node->getAttitude() };
        // QA: OPENMW_LAMP_STATIC_LOG=1 logs each change (and MWShadowTechnique the faces drawn)
        static const bool qaLog = std::getenv("OPENMW_LAMP_STATIC_LOG") != nullptr;
        if (qaLog)
            Log(Debug::Info) << "Lamp static change: " << ptr.getCellRef().getRefId().toDebugString() << " "
                             << ptr.getTypeDescription() << (added ? " added" : moved ? " moved" : " always") << " r "
                             << bound.radius();
    }

    void RenderingManager::rotateObject(const MWWorld::Ptr& ptr, const osg::Quat& rot)
    {
        if (ptr == mCamera->getTrackingPtr() && !mCamera->isVanityOrPreviewModeEnabled())
        {
            mCamera->rotateCameraToTrackingPtr();
        }

        ptr.getRefData().getBaseNode()->setAttitude(rot);
        markLampStaticChange(ptr, LampStaticChange::Moved);
    }

    void RenderingManager::moveObject(const MWWorld::Ptr& ptr, const osg::Vec3f& pos)
    {
        ptr.getRefData().getBaseNode()->setPosition(pos);
        markLampStaticChange(ptr, LampStaticChange::Moved);
    }

    void RenderingManager::scaleObject(const MWWorld::Ptr& ptr, const osg::Vec3f& scale)
    {
        ptr.getRefData().getBaseNode()->setScale(scale);
        markLampStaticChange(ptr, LampStaticChange::PlacedOrTaken);

        if (ptr == mCamera->getTrackingPtr()) // update height of camera
            mCamera->processViewChange();
    }

    void RenderingManager::removeObject(const MWWorld::Ptr& ptr)
    {
        markLampStaticChange(ptr, LampStaticChange::PlacedOrTaken);
        mLampStaticMarks.erase(ptr.getBase());
        mActorsPaths->remove(ptr);
        mObjects->removeObject(ptr);
        mWater->removeEmitter(ptr);
    }

    void RenderingManager::setWaterEnabled(bool enabled)
    {
        mWater->setEnabled(enabled);
        mSky->setWaterEnabled(enabled);
        mStateUpdater->setWaterEnabled(mWater->isVisible());

        mPostProcessor->getStateUpdater()->setIsWaterEnabled(enabled);
    }

    void RenderingManager::setWaterHeight(float height)
    {
        mWater->setCullCallback(mTerrain->getHeightCullCallback(height, Mask_Water));
        mWater->setHeight(height);
        mSky->setWaterHeight(height);
        mStateUpdater->setWaterHeight(height);

        mPostProcessor->getStateUpdater()->setWaterHeight(height);
    }

    std::vector<char> RenderingManager::screenshot(int w, int h)
    {
        osg::ref_ptr<osg::Image> image(new osg::Image);
        mScreenshotManager->screenshot(image.get(), w, h);

        osgDB::ReaderWriter* readerwriter = osgDB::Registry::instance()->getReaderWriterForExtension("jpg");
        if (!readerwriter)
        {
            Log(Debug::Error) << "Error: Unable to write screenshot, can't find a jpg ReaderWriter";
            return {};
        }

        std::ostringstream ostream;
        osgDB::ReaderWriter::WriteResult result = readerwriter->writeImage(*image, ostream);
        if (!result.success())
        {
            Log(Debug::Error) << "Error: Unable to write screenshot: " << result.message() << " code "
                              << result.status();
            return {};
        }

        const std::string data = ostream.str();
        return std::vector<char>(data.begin(), data.end());
    }

    osg::BoundingBox RenderingManager::getObjectBounds(const MWWorld::Ptr& ptr, unsigned int ignoreMask) const
    {
        SceneUtil::PositionAttitudeTransform* baseNode = ptr.getRefData().getBaseNode();
        if (baseNode == nullptr)
            return {};
        osg::ComputeBoundsVisitor computeBounds;
        // local: the player's shadow body is not part of the object's size
        computeBounds.setTraversalMask(~(ignoreMask | Mask_ShadowBody));
        baseNode->accept(computeBounds);
        return computeBounds.getBoundingBox();
    }

    osg::Vec2f RenderingManager::getScreenCoords(const osg::BoundingBox& bb)
    {
        if (bb.valid())
        {
            const osg::Matrix viewProj
                = mViewer->getCamera()->getViewMatrix() * mViewer->getCamera()->getProjectionMatrix();
            const osg::Vec3f worldPoint((bb.xMin() + bb.xMax()) * 0.5f, (bb.yMin() + bb.yMax()) * 0.5f, bb.zMax());
            const osg::Vec4f clipPoint = osg::Vec4f(worldPoint, 1.0f) * viewProj;
            if (clipPoint.w() > 0.f)
            {
                const float screenPointX = (clipPoint.x() / clipPoint.w() + 1.f) * 0.5f;
                const float screenPointY = (clipPoint.y() / clipPoint.w() - 1.f) * (-0.5f);
                if (screenPointX >= 0.f && screenPointX <= 1.f && screenPointY >= 0.f && screenPointY <= 1.f)
                    return osg::Vec2f(screenPointX, screenPointY);
            }
        }

        return osg::Vec2f(0.5f, 0.f);
    }

    RenderingManager::RayResult getIntersectionResult(osgUtil::LineSegmentIntersector* intersector,
        const osg::ref_ptr<osgUtil::IntersectionVisitor>& visitor, std::span<const MWWorld::Ptr> ignoreList = {})
    {
        constexpr auto nonObjectWorldMask = Mask_Terrain | Mask_Water;
        RenderingManager::RayResult result;
        result.mHit = false;
        result.mRatio = 0;

        if (!intersector->containsIntersections())
            return result;

        auto test = [&](const osgUtil::LineSegmentIntersector::Intersection& intersection) {
            const MWWorld::Ptr* hitPtr = nullptr;
            std::vector<const RefnumMarker*> refnumMarkers;
            bool hitNonObjectWorld = false;
            for (osg::Node* node : intersection.nodePath)
            {
                const auto& nodeMask = node->getNodeMask();
                if (!hitNonObjectWorld)
                    hitNonObjectWorld = nodeMask & nonObjectWorldMask;

                SceneUtil::forEachUserData<MWWorld::Ptr>(*node, [&](const MWWorld::Ptr& ptr) {
                    if (std::find(ignoreList.begin(), ignoreList.end(), ptr) == ignoreList.end())
                        hitPtr = &ptr;
                });
                SceneUtil::forEachUserData<RefnumMarker>(
                    *node, [&](const RefnumMarker& marker) { refnumMarkers.push_back(&marker); });
            }

            if (hitPtr)
                result.mHitObject = *hitPtr;

            unsigned int vertexCounter = 0;
            for (unsigned int i = 0; i < refnumMarkers.size(); ++i)
            {
                unsigned int intersectionIndex = intersection.indexList.empty() ? 0 : intersection.indexList[0];
                if (!refnumMarkers[i]->mNumVertices
                    || (intersectionIndex >= vertexCounter
                        && intersectionIndex < vertexCounter + refnumMarkers[i]->mNumVertices))
                {
                    auto it = std::find_if(
                        ignoreList.begin(), ignoreList.end(), [target = refnumMarkers[i]->mRefnum](const auto& ptr) {
                            return target == ptr.getCellRef().getRefNum();
                        });

                    if (it == ignoreList.end())
                    {
                        result.mHitRefnum = refnumMarkers[i]->mRefnum;
                    }

                    break;
                }
                vertexCounter += refnumMarkers[i]->mNumVertices;
            }

            if (!result.mHitObject.isEmpty() || result.mHitRefnum.isSet() || hitNonObjectWorld)
            {
                result.mHit = true;
                result.mHitPointWorld = intersection.getWorldIntersectPoint();
                result.mHitNormalWorld = intersection.getWorldIntersectNormal();
                result.mHitNormalWorld.normalize(); // of a scaled object it isn't
                result.mRatio = static_cast<float>(intersection.ratio);
            }
        };

        if (ignoreList.empty() || intersector->getIntersectionLimit() != osgUtil::LineSegmentIntersector::NO_LIMIT)
        {
            test(intersector->getFirstIntersection());
        }
        else
        {
            for (const auto& intersection : intersector->getIntersections())
            {
                test(intersection);

                if (result.mHit)
                {
                    break;
                }
            }
        }

        return result;
    }

    class IntersectionVisitorWithIgnoreList : public osgUtil::IntersectionVisitor
    {
    public:
        bool skipTransform(osg::Transform& transform)
        {
            // Looking the object up costs more than testing the bounds, which rules out all but a few of the scene.
            if (mContainsPagedRefs || mIgnoreList.empty() || !enter(transform))
                return false;

            if (const MWWorld::Ptr* p = SceneUtil::findUserData<MWWorld::Ptr>(transform))
                return std::find(mIgnoreList.begin(), mIgnoreList.end(), *p) != mIgnoreList.end();

            return false;
        }

        void apply(osg::Transform& transform) override
        {
            if (skipTransform(transform))
            {
                return;
            }
            osgUtil::IntersectionVisitor::apply(transform);
        }

        void setIgnoreList(std::span<const MWWorld::Ptr> ignoreList) { mIgnoreList = ignoreList; }
        void setContainsPagedRefs(bool contains) { mContainsPagedRefs = contains; }

    private:
        std::span<const MWWorld::Ptr> mIgnoreList;
        bool mContainsPagedRefs = false;
    };

    osg::ref_ptr<osgUtil::IntersectionVisitor> RenderingManager::getIntersectionVisitor(
        osgUtil::Intersector* intersector, bool ignorePlayer, bool ignoreActors, bool ignoreTerrain,
        std::span<const MWWorld::Ptr> ignoreList)
    {
        if (!mIntersectionVisitor)
            mIntersectionVisitor = new IntersectionVisitorWithIgnoreList;

        mIntersectionVisitor->setIgnoreList(ignoreList);
        mIntersectionVisitor->setContainsPagedRefs(false);

        MWWorld::Scene* worldScene = MWBase::Environment::get().getWorldScene();
        for (const auto& ptr : ignoreList)
        {
            if (worldScene->isPagedRef(ptr))
            {
                mIntersectionVisitor->setContainsPagedRefs(true);
                intersector->setIntersectionLimit(osgUtil::LineSegmentIntersector::NO_LIMIT);
                break;
            }
        }

        mIntersectionVisitor->setTraversalNumber(mViewer->getFrameStamp()->getFrameNumber());
        mIntersectionVisitor->setFrameStamp(mViewer->getFrameStamp());
        mIntersectionVisitor->setIntersector(intersector);
        // Terrain picks its LOD from the eye point.
        mIntersectionVisitor->setReferenceEyePoint(osg::Vec3f());
        mIntersectionVisitor->setReferenceEyePointCoordinateFrame(osgUtil::Intersector::VIEW);

        unsigned int mask = ~0u;
        mask &= ~(Mask_RenderToTexture | Mask_Sky | Mask_Debug | Mask_Effect | Mask_Water | Mask_SimpleWater
            | Mask_Groundcover | Mask_ShadowBody);
        if (ignorePlayer)
            mask &= ~(Mask_Player);
        if (ignoreActors)
            mask &= ~(Mask_Actor | Mask_Player);
        if (ignoreTerrain)
            mask &= ~(Mask_Terrain);

        mIntersectionVisitor->setTraversalMask(mask);
        return mIntersectionVisitor;
    }

    RenderingManager::RayResult RenderingManager::castRay(const osg::Vec3f& origin, const osg::Vec3f& dest,
        bool ignorePlayer, bool ignoreActors, bool ignoreTerrain, std::span<const MWWorld::Ptr> ignoreList,
        bool drawnOnly)
    {
        constexpr auto frame = osgUtil::Intersector::MODEL;
        osg::ref_ptr<osgUtil::LineSegmentIntersector> intersector(drawnOnly
                ? new SceneUtil::DrawnFacesIntersector(frame, origin, dest)
                : new osgUtil::LineSegmentIntersector(frame, origin, dest));
        intersector->setIntersectionLimit(osgUtil::LineSegmentIntersector::LIMIT_NEAREST);

        osg::ref_ptr<osgUtil::IntersectionVisitor> visitor
            = getIntersectionVisitor(intersector, ignorePlayer, ignoreActors, ignoreTerrain, ignoreList);
        visitor->setReferenceEyePoint(origin);
        visitor->setReferenceEyePointCoordinateFrame(osgUtil::Intersector::MODEL);
        mRootNode->accept(*visitor);

        return getIntersectionResult(intersector, mIntersectionVisitor, ignoreList);
    }

    RenderingManager::RayResult RenderingManager::castCameraToViewportRay(
        const float nX, const float nY, float maxDistance, bool ignorePlayer, bool ignoreActors, bool ignoreTerrain)
    {
        osg::ref_ptr<osgUtil::LineSegmentIntersector> intersector(new osgUtil::LineSegmentIntersector(
            osgUtil::LineSegmentIntersector::PROJECTION, nX * 2.f - 1.f, nY * (-2.f) + 1.f));

        osg::Vec3d dist(0.f, 0.f, -maxDistance);

        dist = dist * mViewer->getCamera()->getProjectionMatrix();

        osg::Vec3d end = intersector->getEnd();
        end.z() = dist.z();
        intersector->setEnd(end);
        intersector->setIntersectionLimit(osgUtil::LineSegmentIntersector::LIMIT_NEAREST);

        mViewer->getCamera()->accept(*getIntersectionVisitor(intersector, ignorePlayer, ignoreActors, ignoreTerrain));

        return getIntersectionResult(intersector, mIntersectionVisitor);
    }

    void RenderingManager::updatePtr(const MWWorld::Ptr& old, const MWWorld::Ptr& updated)
    {
        mObjects->updatePtr(old, updated);
        mActorsPaths->updatePtr(old, updated);
    }

    void RenderingManager::spawnEffect(VFS::Path::NormalizedView model, std::string_view texture,
        const osg::Vec3f& worldPosition, float scale, bool isMagicVFX, bool useAmbientLight, std::string_view effectId,
        bool loop)
    {
        mEffectManager->addEffect(model, texture, worldPosition, scale, isMagicVFX, useAmbientLight, effectId, loop);
    }

    void RenderingManager::removeEffect(std::string_view effectId)
    {
        mEffectManager->removeEffect(effectId);
    }

    void RenderingManager::notifyWorldSpaceChanged()
    {
        mEffectManager->clear();
        mWater->clearRipples();
    }

    void RenderingManager::clear()
    {
        mSky->setMoonColour(false);

        notifyWorldSpaceChanged();
        for (const auto& chunk : mWorldspaceChunks)
        {
            if (chunk.second.mObjectPaging != nullptr)
                chunk.second.mObjectPaging->clear();
            if (chunk.second.mLandmarkPaging != nullptr)
                chunk.second.mLandmarkPaging->clear();
        }
    }

    MWRender::Animation* RenderingManager::getAnimation(const MWWorld::Ptr& ptr)
    {
        if (mPlayerAnimation.get() && ptr == mPlayerAnimation->getPtr())
            return mPlayerAnimation.get();

        return mObjects->getAnimation(ptr);
    }

    const MWRender::Animation* RenderingManager::getAnimation(const MWWorld::ConstPtr& ptr) const
    {
        if (mPlayerAnimation.get() && ptr == mPlayerAnimation->getPtr())
            return mPlayerAnimation.get();

        return mObjects->getAnimation(ptr);
    }

    PostProcessor* RenderingManager::getPostProcessor()
    {
        return mPostProcessor;
    }

    void RenderingManager::setupPlayer(const MWWorld::Ptr& player)
    {
        if (!mPlayerNode)
        {
            mPlayerNode = new SceneUtil::PositionAttitudeTransform;
            mPlayerNode->setNodeMask(Mask_Player);
            mPlayerNode->setName("Player Root");
            mSceneRoot->addChild(mPlayerNode);
        }

        mPlayerNode->setUserDataContainer(new osg::DefaultUserDataContainer);
        SceneUtil::addUserData(*mPlayerNode, player);

        player.getRefData().setBaseNode(mPlayerNode);

        mWater->removeEmitter(player);
        mWater->addEmitter(player);
    }

    void RenderingManager::renderPlayer(const MWWorld::Ptr& player)
    {
        if (mPlayerAnimation)
            mPlayerAnimation->setEquipmentFollower(nullptr);
        mPlayerShadowBody.reset();
        mPlayerAnimation = std::make_unique<NpcAnimation>(player, player.getRefData().getBaseNode(), mResourceSystem, 0,
            NpcAnimation::VM_Normal, mFirstPersonFieldOfView);
        if (Settings::shadows().mEnableShadows && Settings::shadows().mPlayerShadows
            && Settings::shadows().mPlayerShadowsInFirstPerson)
        {
            mPlayerShadowBody = std::make_unique<NpcAnimation>(
                player, player.getRefData().getBaseNode(), mResourceSystem, true, NpcAnimation::VM_Normal);
            mPlayerShadowBody->setShadowOnly();
            mPlayerAnimation->setEquipmentFollower(mPlayerShadowBody.get());
        }

        mCamera->setAnimation(mPlayerAnimation.get());
        mCamera->attachTo(player);
    }

    void RenderingManager::rebuildPtr(const MWWorld::Ptr& ptr)
    {
        NpcAnimation* anim = nullptr;
        if (ptr == mPlayerAnimation->getPtr())
            anim = mPlayerAnimation.get();
        else
            anim = dynamic_cast<NpcAnimation*>(mObjects->getAnimation(ptr));
        if (anim)
        {
            anim->rebuild();
            if (anim == mPlayerAnimation.get() && mPlayerShadowBody)
                mPlayerShadowBody->rebuild();
            if (mCamera->getTrackingPtr() == ptr)
            {
                mCamera->attachTo(ptr);
                mCamera->setAnimation(anim);
            }
        }
    }

    void RenderingManager::addWaterRippleEmitter(const MWWorld::Ptr& ptr)
    {
        mWater->addEmitter(ptr);
    }

    void RenderingManager::removeWaterRippleEmitter(const MWWorld::Ptr& ptr)
    {
        mWater->removeEmitter(ptr);
    }

    void RenderingManager::emitWaterRipple(const osg::Vec3f& pos)
    {
        mWater->emitRipple(pos);
    }

    void RenderingManager::updateProjectionMatrix()
    {
        if (mNearClip < 0.0f)
            throw std::runtime_error("Near clip is less than zero");
        if (mViewDistance < mNearClip)
            throw std::runtime_error("Viewing distance is less than near clip");

        const int width = Settings::video().mResolutionX;
        const int height = Settings::video().mResolutionY;

        const double aspect = (height == 0) ? 1.0 : static_cast<double>(width) / height;
        const float fov = mFieldOfViewOverridden ? mFieldOfViewOverride : mFieldOfView;

        const float farClip = getFarClipDistance();

        osg::Matrix unreversedProjectionMatrix = osg::Matrix::perspective(fov, aspect, mNearClip, farClip);

        osg::Matrix projectionMatrix = SceneUtil::AutoDepth::isReversed()
            ? SceneUtil::getReversedZProjectionMatrixAsPerspective(fov, aspect, mNearClip, farClip)
            : unreversedProjectionMatrix;

        if (width != 0 && height != 0)
        {
            double offsetX = (mProjectionOffset.x() / width) * 2.0;
            double offsetY = (mProjectionOffset.y() / height) * 2.0;

            const osg::Matrix translation = osg::Matrix::translate(offsetX, offsetY, 0.0);

            projectionMatrix.postMult(translation);
            unreversedProjectionMatrix.postMult(translation);
        }

        // We always set the cameras projection matrix to the un-reversed variant for correct frustum culling.
        mViewer->getCamera()->setProjectionMatrix(unreversedProjectionMatrix);

        mPerViewUniformStateUpdater->setProjectionMatrix(projectionMatrix);

        mSharedUniformStateUpdater->setNear(mNearClip);
        mSharedUniformStateUpdater->setFar(farClip);

        // The scene renders at the scaled resolution (as PostProcessor::renderWidth/renderHeight compute it).
        const float scale = static_cast<float>(Settings::video().mResolutionScale);
        const auto scaled = [scale](int size) { return std::max(1, static_cast<int>(size * scale)); };

        if (Stereo::getStereo())
        {
            auto res = Stereo::Manager::instance().eyeResolution();
            setScreenRes(scaled(res.x()), scaled(res.y()));
            Stereo::Manager::instance().setMasterProjectionMatrix(mPerViewUniformStateUpdater->getProjectionMatrix());
        }
        else
        {
            setScreenRes(scaled(width), scaled(height));
        }

        // Since our fog is not radial yet, we should take FOV in account, otherwise terrain near viewing distance may
        // disappear. Limit FOV here just for sure, otherwise viewing distance can be too high.
        float distanceMult = std::cos(osg::DegreesToRadians(std::min(fov, 140.f)) / 2.f);
        float terrainDistanceMult = distanceMult;
        if (mDetailClip)
        {
            // With a horizon the far edge is visible across the whole screen width, so compensate for the
            // horizontal half-angle as well: at 16:10 and 80 degrees the vertical one alone ends terrain at
            // the screen's sides at about 0.78 of the far clip. Objects keep the existing range.
            const double halfHeight = std::tan(osg::DegreesToRadians(std::min(fov, 140.f)) / 2.0);
            const float horizontalHalfAngle = static_cast<float>(std::atan(halfHeight * aspect));
            terrainDistanceMult
                = std::min(distanceMult, std::cos(std::min(horizontalHalfAngle, osg::DegreesToRadians(70.f))));
        }
        mTerrain->setViewDistance(farClip * (terrainDistanceMult ? 1.f / terrainDistanceMult : 1.f));
        updateDetailClip(distanceMult ? 1.f / distanceMult : 1.f);

        if (mPostProcessor)
        {
            mPostProcessor->getStateUpdater()->setProjectionMatrix(mPerViewUniformStateUpdater->getProjectionMatrix());
            mPostProcessor->getStateUpdater()->setFov(fov);
        }
    }

    void RenderingManager::setScreenRes(int width, int height)
    {
        mSharedUniformStateUpdater->setScreenRes(static_cast<float>(width), static_cast<float>(height));
    }

    void RenderingManager::updateTextureFiltering()
    {
        mViewer->stopThreading();

        mResourceSystem->getSceneManager()->setFilterSettings(Settings::general().mTextureMagFilter,
            Settings::general().mTextureMinFilter, Settings::general().mTextureMipmap,
            static_cast<float>(Settings::general().mAnisotropy));

        mTerrain->updateTextureFiltering();
        mWater->processChangedSettings({});

        mViewer->startThreading();
    }

    void RenderingManager::updateAmbient()
    {
        osg::Vec4f color = mAmbientColor;

        if (mNightEyeFactor > 0.f)
            color += osg::Vec4f(0.7f, 0.7f, 0.7f, 0.0f) * mNightEyeFactor;

        mSunLight->setAmbient(color);

        mPostProcessor->getStateUpdater()->setAmbientColor(color);
        mStateUpdater->setAmbientColor(color);
    }

    RenderingManager::WorldspaceChunkMgr& RenderingManager::getWorldspaceChunkMgr(ESM::RefId worldspace)
    {
        auto existingChunkMgr = mWorldspaceChunks.find(worldspace);
        if (existingChunkMgr != mWorldspaceChunks.end())
            return existingChunkMgr->second;
        RenderingManager::WorldspaceChunkMgr newChunkMgr;

        const float lodFactor = Settings::terrain().mLodFactor;
        const bool groundcover = Settings::groundcover().mEnabled && worldspace == ESM::Cell::sDefaultWorldspaceId;
        const bool distantTerrain = Settings::terrain().mDistantTerrain;
        const double expiryDelay = Settings::cells().mCacheExpiryDelay;
        if (distantTerrain || groundcover)
        {
            const int compMapResolution = Settings::terrain().mCompositeMapResolution;
            const int compMapPower = Settings::terrain().mCompositeMapLevel;
            const float compMapLevel = static_cast<float>(std::pow(2, compMapPower));
            const int vertexLodMod = Settings::terrain().mVertexLodMod;
            const float maxCompGeometrySize = Settings::terrain().mMaxCompositeGeometrySize;
            const bool debugChunks = Settings::terrain().mDebugChunks;
            auto quadTreeWorld = std::make_unique<Terrain::QuadTreeWorld>(mSceneRoot, mRootNode, mResourceSystem,
                mTerrainStorage.get(), Mask_Terrain, Mask_PreCompile, Mask_Debug, compMapResolution, compMapLevel,
                lodFactor, vertexLodMod, maxCompGeometrySize, debugChunks, worldspace, expiryDelay);
            quadTreeWorld->setPreloadThreads(static_cast<unsigned int>(Settings::cells().mPreloadNumThreads.get()));
            if (Settings::terrain().mObjectPaging)
            {
                newChunkMgr.mObjectPaging
                    = std::make_unique<ObjectPaging>(mResourceSystem->getSceneManager(), worldspace);
                if (mDetailClip)
                    newChunkMgr.mObjectPaging->setDetailClip(mDetailClip, 0, mObjectPagingMaxLod);
                quadTreeWorld->addChunkManager(newChunkMgr.mObjectPaging.get());
                mResourceSystem->addResourceManager(newChunkMgr.mObjectPaging.get());
                // Landmarks: large objects leave the detail layer and are drawn to the horizon by their own
                // paging layer, so they neither end at the detail distance nor are drawn twice.
                const float landmarkRadius = Settings::camera().mHorizonLandmarkRadius;
                const float landmarkLodRadius = Settings::camera().mHorizonLandmarkLodRadius;
                if (mDetailClip && landmarkRadius > 0.f)
                {
                    newChunkMgr.mObjectPaging->setLandmarkRadius(landmarkRadius, landmarkLodRadius);
                    newChunkMgr.mLandmarkPaging
                        = std::make_unique<ObjectPaging>(mResourceSystem->getSceneManager(), worldspace);
                    newChunkMgr.mLandmarkPaging->setLandmark(Settings::camera().mHorizonObjectMinSize, landmarkRadius,
                        landmarkLodRadius, Settings::camera().mHorizonLandmarkCoarseDistance,
                        Settings::camera().mHorizonLandmarkMergeFactor);
                    quadTreeWorld->addChunkManager(newChunkMgr.mLandmarkPaging.get());
                    mResourceSystem->addResourceManager(newChunkMgr.mLandmarkPaging.get());
                }
            }
            if (groundcover)
            {
                const float groundcoverDistance = Settings::groundcover().mRenderingDistance;
                const float density = Settings::groundcover().mDensity;

                newChunkMgr.mGroundcover = std::make_unique<Groundcover>(mResourceSystem->getSceneManager(), density,
                    Settings::groundcover().mDistantDensity, Settings::groundcover().mNearDensity,
                    groundcoverDistance, mGroundCoverStore, mTerrainStorage.get());
                quadTreeWorld->addChunkManager(newChunkMgr.mGroundcover.get());
                mResourceSystem->addResourceManager(newChunkMgr.mGroundcover.get());
                // far cards (local): a second groundcover layer of camera-facing cards out to [Groundcover] far
                // distance
                const float farDistance = Settings::groundcover().mFarDistance;
                if (farDistance > groundcoverDistance)
                {
                    newChunkMgr.mGroundcoverFar = std::make_unique<Groundcover>(mResourceSystem->getSceneManager(),
                        density, 1.f, 1.f, farDistance, mGroundCoverStore, mTerrainStorage.get());
                    newChunkMgr.mGroundcoverFar->setCards(Settings::groundcover().mFarDensity, groundcoverDistance * 0.9f);
                    quadTreeWorld->addChunkManager(newChunkMgr.mGroundcoverFar.get());
                    mResourceSystem->addResourceManager(newChunkMgr.mGroundcoverFar.get());
                }
            }
            newChunkMgr.mTerrain = std::move(quadTreeWorld);
        }
        else
            newChunkMgr.mTerrain = std::make_unique<Terrain::TerrainGrid>(mSceneRoot, mRootNode, mResourceSystem,
                mTerrainStorage.get(), Mask_Terrain, worldspace, expiryDelay, Mask_PreCompile, Mask_Debug);

        newChunkMgr.mTerrain->setTargetFrameRate(Settings::cells().mTargetFramerate);
        float distanceMult = std::cos(osg::DegreesToRadians(std::min(mFieldOfView, 140.f)) / 2.f);
        newChunkMgr.mTerrain->setViewDistance(getFarClipDistance() * (distanceMult ? 1.f / distanceMult : 1.f));
        newChunkMgr.mTerrain->enableHeightCullCallback(Settings::terrain().mWaterCulling);

        return mWorldspaceChunks.emplace(worldspace, std::move(newChunkMgr)).first->second;
    }

    void RenderingManager::reportStats() const
    {
        osg::Stats* stats = mViewer->getViewerStats();
        unsigned int frameNumber = mViewer->getFrameStamp()->getFrameNumber();
        if (stats->collectStats("resource"))
        {
            mTerrain->reportStats(frameNumber, stats);
        }
    }

    void RenderingManager::processChangedSettings(const Settings::CategorySettingVector& changed)
    {
        // Only perform a projection matrix update once if a relevant setting is changed.
        bool updateProjection = false;

        for (Settings::CategorySettingVector::const_iterator it = changed.begin(); it != changed.end(); ++it)
        {
            if (it->first == "Game" && it->second == "actor animation lod distance")
            {
                SceneUtil::Skeleton::setUpdateLodDistance(Settings::game().mActorAnimationLodDistance);
            }
            else if (it->first == "Camera" && it->second == "field of view")
            {
                mFieldOfView = Settings::camera().mFieldOfView;
                updateProjection = true;
            }
            else if (it->first == "Video" && (it->second == "resolution x" || it->second == "resolution y"))
            {
                updateProjection = true;
            }
            else if (it->first == "Video" && it->second == "resolution scale")
            {
                mPostProcessor->resize();
            }
            else if (it->first == "Camera" && it->second == "viewing distance")
            {
                setViewDistance(Settings::camera().mViewingDistance);
            }
            else if (it->first == "General"
                && (it->second == "texture filter" || it->second == "texture mipmap" || it->second == "anisotropy"))
            {
                updateTextureFiltering();
            }
            else if (it->first == "Water")
            {
                mWater->processChangedSettings(changed);
            }
            else if (it->first == "Shaders"
                && (it->second == "minimum interior brightness" || it->second == "interior ambient strength"
                    || it->second == "interior sun strength"))
            {
                if (MWMechanics::getPlayer().isInCell())
                    configureAmbient(*MWMechanics::getPlayer().getCell()->getCell());
            }
            else if (it->first == "Shaders"
                && (it->second == "force per pixel lighting" || it->second == "classic falloff"
                    || it->second == "clamp lighting"))
            {
                mViewer->stopThreading();

                auto defines = mResourceSystem->getSceneManager()->getShaderManager().getGlobalDefines();
                defines["forcePPL"] = Settings::shaders().mForcePerPixelLighting ? "1" : "0";
                defines["classicFalloff"] = Settings::shaders().mClassicFalloff ? "1" : "0";
                defines["clamp"] = Settings::shaders().mClampLighting ? "1" : "0";
                mResourceSystem->getSceneManager()->getShaderManager().setGlobalDefines(defines);

                if (MWMechanics::getPlayer().isInCell() && it->second == "classic falloff")
                    configureAmbient(*MWMechanics::getPlayer().getCell()->getCell());

                mViewer->startThreading();
            }
            else if (it->first == "Shaders"
                && (it->second == "light radius multiplier" || it->second == "maximum light distance"
                    || it->second == "light fade start" || it->second == "max lights"
                    || it->second == "clustered lighting" || it->second == "particle point lighting"))
            {
                if (MWMechanics::getPlayer().isInCell())
                    configureAmbient(*MWMechanics::getPlayer().getCell()->getCell());

                LightManagerUpdateVisitor visitor;
                bool lightManagersUpdated = false;

                if (it->second == "max lights" || it->second == "clustered lighting"
                    || it->second == "particle point lighting")
                {
                    mViewer->stopThreading();

                    visitor.setDoThreadUnsafeOps(true);
                    mViewer->getSceneData()->accept(visitor);
                    lightManagersUpdated = true;

                    auto defines = mResourceSystem->getSceneManager()->getShaderManager().getGlobalDefines();
                    for (const auto& [name, key] : getLightRoot()->getLightDefines())
                        defines[name] = key;
                    defines["particlePointLighting"] = Settings::shaders().mParticlePointLighting ? "1" : "0";
                    mResourceSystem->getSceneManager()->getShaderManager().setGlobalDefines(defines);

                    mStateUpdater->reset();

                    mViewer->startThreading();
                }

                if (!lightManagersUpdated)
                    mViewer->getSceneData()->accept(visitor);
            }
            else if (it->first == "Shadows")
            {
                mViewer->stopThreading();
                mShadowManager->setupShadowSettings(
                    Settings::shadows(), mResourceSystem->getSceneManager()->getShaderManager());
                mShadowManager->setIndoorShadowCastingMask(getIndoorShadowCastingMask());
                mShadowManager->setOutdoorShadowCastingMask(getOutdoorShadowCastingMask());
                if (mSky->isEnabled())
                    mShadowManager->enableOutdoorMode();
                else
                    mShadowManager->enableIndoorMode(Settings::shadows());

                applyShadowDefines(false);
                mViewer->startThreading();
            }
            else if (it->first == "Post Processing" && it->second == "enabled")
            {
                if (Settings::postProcessing().mEnabled)
                    mPostProcessor->enable();
                else
                {
                    mPostProcessor->disable();
                    if (auto* hud = MWBase::Environment::get().getWindowManager()->getPostProcessorHud())
                        hud->setVisible(false);
                }
            }
        }

        if (updateProjection)
        {
            updateProjectionMatrix();
        }
    }

    void RenderingManager::setViewDistance(float distance, bool delay)
    {
        mViewDistance = distance;

        if (delay)
        {
            mUpdateProjectionMatrix = true;
            return;
        }

        updateProjectionMatrix();
    }

    float RenderingManager::getFarClipDistance() const
    {
        return mDetailClip ? std::max(mViewDistance, mHorizonDistance) : mViewDistance;
    }

    void RenderingManager::updateDetailClip(float distanceMult)
    {
        if (!mDetailClip)
            return;

        const bool split = mViewDistance < getFarClipDistance();
        mDetailClip->set(mViewDistance, split);

        if (!mObjectPaging)
            return;

        // Paged objects are only built for chunk sizes that can come within the detail distance, so the
        // extended terrain ring does not also build object chunks. The limit is a quad tree LOD level, which a
        // terrain view entry keeps for as long as it exists, so a chunk never stays missing once it is allowed.
        // Growing the limit needs a view rebuild; shrinking waits for a clear margin so that a view distance
        // hovering around a threshold does not rebuild repeatedly.
        const auto lodLevel = [](float distance) {
            // Terrain::QuadTreeWorld's distance-to-LOD conversion for ESM3 worldspaces (chunk min size 1/8).
            const float unit = Constants::CellSizeInUnits / 8.f * Settings::terrain().mLodFactor;
            unsigned int n = static_cast<unsigned int>(std::max(distance / unit, 1.f));
            unsigned int level = 0;
            while (n >>= 1)
                ++level;
            return level;
        };
        constexpr float viewReuseDistance = 150.f;
        const float buildDistance = mViewDistance * distanceMult + viewReuseDistance;
        unsigned int maxLod = split ? lodLevel(buildDistance) : ~0u;
        if (split && mObjectPagingMaxLod != ~0u && maxLod < mObjectPagingMaxLod
            && lodLevel(buildDistance * 1.5f) >= mObjectPagingMaxLod)
            maxLod = mObjectPagingMaxLod;
        if (maxLod == mObjectPagingMaxLod)
            return;
        mObjectPagingMaxLod = maxLod;
        mObjectPaging->setDetailClip(mDetailClip, 0, maxLod);
        mTerrain->rebuildViews();
    }

    float RenderingManager::getResolutionScale() const
    {
        return Settings::video().mResolutionScale;
    }

    void RenderingManager::setResolutionScale(float scale)
    {
        scale = std::clamp(scale, 0.1f, 1.0f);
        Settings::video().mResolutionScale.set(scale);

        if (mPostProcessor)
        {
            mPostProcessor->resize();
        }
    }

    float RenderingManager::getTerrainHeightAt(const osg::Vec3f& pos, ESM::RefId worldspace)
    {
        return getWorldspaceChunkMgr(worldspace).mTerrain->getHeightAt(pos);
    }

    void RenderingManager::overrideFieldOfView(float val)
    {
        if (mFieldOfViewOverridden != true || mFieldOfViewOverride != val)
        {
            mFieldOfViewOverridden = true;
            mFieldOfViewOverride = val;
            updateProjectionMatrix();
        }
    }

    void RenderingManager::setFieldOfView(float val)
    {
        mFieldOfView = val;
        mUpdateProjectionMatrix = true;
    }

    float RenderingManager::getFieldOfView() const
    {
        return mFieldOfViewOverridden ? mFieldOfViewOverridden : mFieldOfView;
    }

    osg::Vec3f RenderingManager::getHalfExtents(const MWWorld::ConstPtr& object) const
    {
        osg::Vec3f halfExtents(0, 0, 0);
        VFS::Path::Normalized modelName(object.getClass().getCorrectedModel(object));
        if (modelName.empty())
            return halfExtents;

        osg::ref_ptr<const osg::Node> node = mResourceSystem->getSceneManager()->getTemplate(modelName);
        osg::ComputeBoundsVisitor computeBoundsVisitor;
        computeBoundsVisitor.setTraversalMask(~(MWRender::Mask_ParticleSystem | MWRender::Mask_Effect));
        const_cast<osg::Node*>(node.get())->accept(computeBoundsVisitor);
        osg::BoundingBox bounds = computeBoundsVisitor.getBoundingBox();

        if (bounds.valid())
        {
            halfExtents[0] = std::abs(bounds.xMax() - bounds.xMin()) / 2.f;
            halfExtents[1] = std::abs(bounds.yMax() - bounds.yMin()) / 2.f;
            halfExtents[2] = std::abs(bounds.zMax() - bounds.zMin()) / 2.f;
        }

        return halfExtents;
    }

    osg::BoundingBox RenderingManager::getCullSafeBoundingBox(const MWWorld::Ptr& ptr) const
    {
        if (ptr.isEmpty())
            return {};

        osg::ref_ptr<SceneUtil::PositionAttitudeTransform> rootNode = ptr.getRefData().getBaseNode();

        // Recalculate bounds on the ptr's template when the object is not loaded or is loaded but paged
        MWWorld::Scene* worldScene = MWBase::Environment::get().getWorldScene();
        if (!rootNode || worldScene->isPagedRef(ptr))
        {
            const VFS::Path::Normalized model(ptr.getClass().getCorrectedModel(ptr));

            if (model.empty())
                return {};

            rootNode = new SceneUtil::PositionAttitudeTransform;
            // Hack even used by osg internally, osg's NodeVisitor won't accept const qualified nodes
            rootNode->addChild(const_cast<osg::Node*>(mResourceSystem->getSceneManager()->getTemplate(model).get()));

            const float refScale = ptr.getCellRef().getScale();
            rootNode->setScale({ refScale, refScale, refScale });
            const auto& rotation = ptr.getCellRef().getPosition().rot;
            if (!ptr.getClass().isActor())
                rootNode->setAttitude(osg::Quat(rotation[0], osg::Vec3(-1, 0, 0))
                    * osg::Quat(rotation[1], osg::Vec3(0, -1, 0)) * osg::Quat(rotation[2], osg::Vec3(0, 0, -1)));
            rootNode->setPosition(ptr.getCellRef().getPosition().asVec3());

            std::unique_ptr<Animation> animation;

            if (ptr.getClass().isNpc())
            {
                rootNode->setNodeMask(Mask_Actor);
                animation = std::make_unique<NpcAnimation>(ptr, osg::ref_ptr<osg::Group>(rootNode), mResourceSystem);
            }
        }

        SceneUtil::CullSafeBoundsVisitor computeBounds;
        // local: nor the player's shadow body (shadow maps only): in first person Lua's getBoundingBox() would grow by
        // the third-person body round the first-person one (taller, with a head), as horizon110 did
        computeBounds.setTraversalMask(
            ~(MWRender::Mask_ParticleSystem | MWRender::Mask_Effect | MWRender::Mask_ShadowBody));
        rootNode->accept(computeBounds);

        return computeBounds.mBoundingBox;
    }

    void RenderingManager::resetFieldOfView()
    {
        if (mFieldOfViewOverridden == true)
        {
            mFieldOfViewOverridden = false;

            updateProjectionMatrix();
        }
    }
    void RenderingManager::exportSceneGraph(
        const MWWorld::Ptr& ptr, const std::filesystem::path& filename, const std::string& format)
    {
        osg::Node* node = mViewer->getSceneData();
        if (!ptr.isEmpty())
            node = ptr.getRefData().getBaseNode();

        SceneUtil::writeScene(node, filename, format);
    }

    LandManager* RenderingManager::getLandManager() const
    {
        return mTerrainStorage->getLandManager();
    }

    void RenderingManager::updateActorPath(const MWWorld::ConstPtr& actor, const std::deque<osg::Vec3f>& path,
        const DetourNavigator::AgentBounds& agentBounds, const osg::Vec3f& start, const osg::Vec3f& end) const
    {
        mActorsPaths->update(actor, path, agentBounds, start, end, mNavigator.getSettings());
    }

    void RenderingManager::removeActorPath(const MWWorld::ConstPtr& actor) const
    {
        mActorsPaths->remove(actor);
    }

    void RenderingManager::setNavMeshNumber(const std::size_t value)
    {
        mNavMeshNumber = value;
    }

    void RenderingManager::updateNavMesh()
    {
        if (!mNavMesh->isEnabled())
            return;

        const auto navMeshes = mNavigator.getNavMeshes();

        auto it = navMeshes.begin();
        for (std::size_t i = 0; it != navMeshes.end() && i < mNavMeshNumber; ++i)
            ++it;
        if (it == navMeshes.end())
        {
            mNavMesh->reset();
        }
        else
        {
            try
            {
                mNavMesh->update(it->second, mNavMeshNumber, mNavigator.getSettings());
            }
            catch (const std::exception& e)
            {
                Log(Debug::Error) << "NavMesh render update exception: " << e.what();
            }
        }
    }

    void RenderingManager::updateRecastMesh()
    {
        if (!mRecastMesh->isEnabled())
            return;

        mRecastMesh->update(mNavigator.getRecastMeshTiles(), mNavigator.getSettings());
    }

    void RenderingManager::setActiveGrid(const osg::Vec4i& grid)
    {
        mTerrain->setActiveGrid(grid);
    }
    bool RenderingManager::pagingEnableObject(int type, const MWWorld::ConstPtr& ptr, bool enabled)
    {
        if (!ptr.isInCell() || !ptr.getCell()->isExterior())
            return false;

        WorldspaceChunkMgr& chunkMgr = getWorldspaceChunkMgr(ptr.getCell()->getCell()->getWorldSpace());
        ObjectPaging* paging = chunkMgr.mObjectPaging.get();
        if (!paging)
            return false;

        const osg::Vec2i cell(ptr.getCell()->getCell()->getGridX(), ptr.getCell()->getCell()->getGridY());
        bool rebuild = paging->enableObject(
            type, ptr.getCellRef().getRefNum(), ptr.getCellRef().getPosition().asVec3(), cell, enabled);
        if (chunkMgr.mLandmarkPaging
            && chunkMgr.mLandmarkPaging->enableObject(
                type, ptr.getCellRef().getRefNum(), ptr.getCellRef().getPosition().asVec3(), cell, enabled))
            rebuild = true;
        if (rebuild)
        {
            chunkMgr.mTerrain->rebuildViews();
            return true;
        }
        return false;
    }
    void RenderingManager::pagingBlacklistObject(int type, const MWWorld::ConstPtr& ptr)
    {
        if (!ptr.isInCell() || !ptr.getCell()->isExterior())
            return;

        WorldspaceChunkMgr& chunkMgr = getWorldspaceChunkMgr(ptr.getCell()->getCell()->getWorldSpace());
        ObjectPaging* paging = chunkMgr.mObjectPaging.get();
        if (!paging)
            return;

        ESM::RefNum refnum = ptr.getCellRef().getRefNum();
        if (!refnum.hasContentFile())
            return;
        if (paging->blacklistObject(type, refnum, ptr.getCellRef().getPosition().asVec3(),
                osg::Vec2i(ptr.getCell()->getCell()->getGridX(), ptr.getCell()->getCell()->getGridY())))
            chunkMgr.mTerrain->rebuildViews();
    }
    bool RenderingManager::pagingUnlockCache()
    {
        bool rebuild = mObjectPaging && mObjectPaging->unlockCache();
        if (mLandmarkPaging && mLandmarkPaging->unlockCache())
            rebuild = true;
        if (rebuild)
        {
            mTerrain->rebuildViews();
            return true;
        }
        return false;
    }
    void RenderingManager::getPagedRefnums(const osg::Vec4i& activeGrid, std::vector<PagedRefKey>& out)
    {
        if (mObjectPaging)
            mObjectPaging->getPagedRefnums(activeGrid, out);
    }

    void RenderingManager::setNavMeshMode(Settings::NavMeshRenderMode value)
    {
        mNavMesh->setMode(value);
    }
}
