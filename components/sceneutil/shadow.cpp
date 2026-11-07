#include "shadow.hpp"

#include <algorithm>
#include <limits>

#include <osgShadow/ShadowSettings>
#include <osgShadow/ShadowedScene>

#include <components/misc/strings/algorithm.hpp>
#include <components/settings/categories/shadows.hpp>
#include <components/settings/values.hpp>
#include <components/stereo/stereomanager.hpp>

#include "mwshadowtechnique.hpp"

namespace SceneUtil
{
    using namespace osgShadow;

    ShadowManager* ShadowManager::sInstance = nullptr;

    const ShadowManager& ShadowManager::instance()
    {
        if (sInstance)
            return *sInstance;
        else
            throw std::logic_error("No ShadowManager exists yet");
    }

    void ShadowManager::setupShadowSettings(
        const Settings::ShadowsCategory& settings, Shader::ShaderManager& shaderManager)
    {
        mEnableShadows = settings.mEnableShadows;

        if (mEnableShadows)
            mShadowTechnique->enableShadows();
        else
            mShadowTechnique->disableShadows();

        mShadowSettings->setReceivesShadowTraversalMask(~0u);

        const int numberOfShadowMapsPerLight = settings.mNumberOfShadowMaps;

        mShadowSettings->setNumShadowMapsPerLight(numberOfShadowMapsPerLight);
        // Indoor shadow occlusion samples one more map per shadow map, on the units after the shadow maps; lamp shadows
        // use the first of them for their atlas, static lamp shadows the next for theirs.
        const bool occlusion = settings.mIndoorShadowOcclusion;
        const bool lamps = settings.mIndoorLampShadows || settings.mOutdoorLampShadows;
        const bool lampStatics = (settings.mIndoorLampShadows && settings.mIndoorLampStaticShadows)
            || (settings.mOutdoorLampShadows && settings.mOutdoorLampStaticShadows);
        const int lampUnits = lamps ? (lampStatics ? 2 : 1) : 0;
        mOutdoorLampStatics = settings.mOutdoorLampStaticShadows;
        const int extraUnits = std::max(occlusion ? numberOfShadowMapsPerLight : 0, lampUnits);
        mShadowSettings->setBaseShadowTextureUnit(shaderManager.reserveGlobalTextureUnits(
            Shader::ShaderManager::Slot::ShadowMaps, numberOfShadowMapsPerLight + extraUnits));
        mShadowTechnique->setOcclusionEnabled(occlusion);

        const float maximumShadowMapDistance = settings.mMaximumShadowMapDistance;
        if (maximumShadowMapDistance > 0)
        {
            const float shadowFadeStart = settings.mShadowFadeStart;
            mShadowTechnique->setMaximumShadowMapDistance(maximumShadowMapDistance);
            mShadowTechnique->setShadowFadeStart(maximumShadowMapDistance * shadowFadeStart);
        }
        else
        {
            mShadowTechnique->setMaximumShadowMapDistance(std::numeric_limits<float>::max());
            mShadowTechnique->setShadowFadeStart(std::numeric_limits<float>::max());
        }

        mShadowSettings->setMinimumShadowMapNearFarRatio(settings.mMinimumLispsmNearFarRatio);

        const std::string& computeSceneBounds = settings.mComputeSceneBounds;
        if (Misc::StringUtils::ciEqual(computeSceneBounds, "primitives"))
            mShadowSettings->setComputeNearFarModeOverride(osg::CullSettings::COMPUTE_NEAR_FAR_USING_PRIMITIVES);
        else if (Misc::StringUtils::ciEqual(computeSceneBounds, "bounds"))
            mShadowSettings->setComputeNearFarModeOverride(osg::CullSettings::COMPUTE_NEAR_FAR_USING_BOUNDING_VOLUMES);
        else
            mShadowSettings->setComputeNearFarModeOverride(osg::CullSettings::DO_NOT_COMPUTE_NEAR_FAR);

        const short mapres = static_cast<short>(settings.mShadowMapResolution);
        mShadowSettings->setTextureSize(osg::Vec2s(mapres, mapres));

        mShadowTechnique->setSplitPointUniformLogarithmicRatio(settings.mSplitPointUniformLogarithmicRatio);
        mShadowTechnique->setSplitPointDeltaBias(settings.mSplitPointBias);

        mShadowTechnique->setShadowUpdateInterval(settings.mShadowUpdateInterval);
        mShadowTechnique->setShadowReuseMaxAge(settings.mShadowReuseMaxAge);
        mShadowTechnique->setShadowSmallFeatureCullingPixelSize(settings.mShadowSmallFeatureCullingPixelSize);
        mShadowTechnique->setStaggerShadowUpdates(settings.mStaggeredShadowUpdates);
        mShadowTechnique->setNearMapEveryFrame(settings.mNearShadowMapEveryFrame);
        mShadowTechnique->setNearMapCache(settings.mNearShadowMapCache);
        mShadowTechnique->setFrustumExpansion(
            settings.mShadowFrustumExpansionBase, settings.mShadowFrustumExpansionPerSkip);
        mShadowTechnique->invalidateShadowMaps();

        mShadowTechnique->setPolygonOffset(settings.mPolygonOffsetFactor, settings.mPolygonOffsetUnits);

        if (settings.mUseFrontFaceCulling)
            mShadowTechnique->enableFrontFaceCulling();
        else
            mShadowTechnique->disableFrontFaceCulling();

        mShadowSettings->setMultipleShadowMapHint(osgShadow::ShadowSettings::CASCADED);

        if (mEnableShadows && settings.mEnableDebugHud)
            mShadowTechnique->enableDebugHUD();
        else
            mShadowTechnique->disableDebugHUD();
    }

    void ShadowManager::setOutdoorShadowCastingMask(unsigned int mask)
    {
        mOutdoorShadowCastingMask = mask;
    }

    void ShadowManager::setIndoorShadowCastingMask(unsigned int mask)
    {
        mIndoorShadowCastingMask = mask;
        // lamp tiles draw the actors only, indoors and out
        mShadowTechnique->setLampCasterMask(mask);
    }

    void ShadowManager::setIndoorOcclusionMask(unsigned int mask)
    {
        mShadowTechnique->setOcclusionTraversalMask(mask);
    }

    void ShadowManager::setOutdoorLampShadows(bool enabled)
    {
        mOutdoorLamps = enabled;
        if (!mIndoorMode)
        {
            mShadowTechnique->setLampMode(enabled, false);
            mShadowTechnique->setLampStaticMode(enabled && mOutdoorLampStatics);
        }
    }

    void ShadowManager::setLampTiles(std::vector<MWShadowTechnique::LampTileSpec> tiles)
    {
        mShadowTechnique->setLampTiles(std::move(tiles));
    }

    void ShadowManager::setLampStatics(std::vector<MWShadowTechnique::LampStaticSpec> statics)
    {
        mShadowTechnique->setLampStatics(std::move(statics));
    }

    void ShadowManager::markLampStaticChange(const osg::BoundingSphere& bound)
    {
        mShadowTechnique->markLampStaticChange(bound);
    }

    void ShadowManager::setLampStaticCasterMask(unsigned int mask)
    {
        mShadowTechnique->setLampStaticCasterMask(mask);
    }

    void ShadowManager::setNearCacheMasks(unsigned int staticMask, unsigned int dynamicMask)
    {
        mShadowTechnique->setNearCacheMasks(staticMask, dynamicMask);
    }

    bool ShadowManager::isLampStaticMode() const
    {
        return mShadowTechnique->isLampStaticMode();
    }

    bool ShadowManager::isIndoorMode() const
    {
        return mIndoorMode;
    }

    bool ShadowManager::isOcclusionActive() const
    {
        return mShadowTechnique->isOcclusionRunning();
    }

    void ShadowManager::setupShaders(Shader::ShaderManager& shaderManager) const
    {
        mShadowTechnique->setupCastingShader(shaderManager);
    }

    void ShadowManager::disableShadowsForStateSet(osg::StateSet& stateset) const
    {
        osg::ref_ptr<osg::Image> fakeShadowMapImage = new osg::Image();
        fakeShadowMapImage->allocateImage(1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT);
        *(float*)fakeShadowMapImage->data() = std::numeric_limits<float>::infinity();
        osg::ref_ptr<osg::Texture> fakeShadowMapTexture = new osg::Texture2D(fakeShadowMapImage);
        fakeShadowMapTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        fakeShadowMapTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        fakeShadowMapTexture->setShadowComparison(true);
        fakeShadowMapTexture->setShadowCompareFunc(osg::Texture::ShadowCompareFunc::ALWAYS);
        for (unsigned int i = mShadowSettings->getBaseShadowTextureUnit();
             i < mShadowSettings->getBaseShadowTextureUnit() + mShadowSettings->getNumShadowMapsPerLight(); ++i)
        {
            stateset.setTextureAttribute(i, fakeShadowMapTexture,
                osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);
            stateset.addUniform(new osg::Uniform(
                ("shadowTexture" + std::to_string(i - mShadowSettings->getBaseShadowTextureUnit())).c_str(),
                static_cast<int>(i)));
        }
        if (mShadowTechnique->isOcclusionEnabled())
        {
            const unsigned int numberOfShadowMaps = mShadowSettings->getNumShadowMapsPerLight();
            for (unsigned int i = 0; i < numberOfShadowMaps; ++i)
            {
                const unsigned int unit = mShadowSettings->getBaseShadowTextureUnit() + numberOfShadowMaps + i;
                stateset.setTextureAttribute(unit, mShadowTechnique->getFallbackOcclusionTexture(),
                    osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);
                stateset.addUniform(
                    new osg::Uniform(("shadowOcclusionMap" + std::to_string(i)).c_str(), static_cast<int>(unit)));
            }
        }
        // Lamp shadows: no light has a tile here (the inventory preview, water reflections), whatever the light lists
        // below say; the atlas sampler points at the first fake shadow map above (the same sampler type, always lit),
        // never at unit 0's diffuse map (two sampler types on one unit fail every draw).
        osg::ref_ptr<osg::Uniform> noLampShadows
            = new osg::Uniform(osg::Uniform::FLOAT, "PointLightLampSlots", Settings::shaders().mMaxLights);
        for (unsigned int i = 0; i < noLampShadows->getNumElements(); ++i)
            noLampShadows->setElement(i, 0.f);
        stateset.addUniform(noLampShadows, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        stateset.addUniform(
            new osg::Uniform("lampShadowAtlas", static_cast<int>(mShadowSettings->getBaseShadowTextureUnit())),
            osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        stateset.addUniform(
            new osg::Uniform("lampStaticAtlas", static_cast<int>(mShadowSettings->getBaseShadowTextureUnit())),
            osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        stateset.addUniform(new osg::Uniform("maximumShadowMapDistance", 0.00001f));
        stateset.addUniform(new osg::Uniform("shadowFadeStart", 0.0f));
    }

    ShadowManager::ShadowManager(osg::ref_ptr<osg::Group> sceneRoot, osg::ref_ptr<osg::Group> rootNode,
        unsigned int outdoorShadowCastingMask, unsigned int indoorShadowCastingMask, unsigned int worldMask,
        const Settings::ShadowsCategory& settings, Shader::ShaderManager& shaderManager)
        : mShadowedScene(new osgShadow::ShadowedScene)
        , mShadowTechnique(new MWShadowTechnique)
        , mOutdoorShadowCastingMask(outdoorShadowCastingMask)
        , mIndoorShadowCastingMask(indoorShadowCastingMask)
    {
        if (sInstance)
            throw std::logic_error("A ShadowManager already exists");

        mShadowedScene->setShadowTechnique(mShadowTechnique);

        if (Stereo::getStereo())
            Stereo::Manager::instance().setShadowTechnique(mShadowTechnique);

        mShadowedScene->addChild(sceneRoot);
        rootNode->addChild(mShadowedScene);
        mShadowedScene->setNodeMask(sceneRoot->getNodeMask());

        mShadowSettings = mShadowedScene->getShadowSettings();
        setupShadowSettings(settings, shaderManager);

        mShadowTechnique->setWorldMask(worldMask);
        mShadowTechnique->setLampCasterMask(mIndoorShadowCastingMask);

        enableOutdoorMode();

        sInstance = this;
    }

    ShadowManager::~ShadowManager()
    {
        if (Stereo::getStereo())
            Stereo::Manager::instance().setShadowTechnique(nullptr);
    }

    Shader::ShaderManager::DefineMap ShadowManager::getShadowDefines(const Settings::ShadowsCategory& settings) const
    {
        if (!settings.mEnableShadows)
            return getShadowsDisabledDefines();

        Shader::ShaderManager::DefineMap definesWithShadows;

        definesWithShadows["shadows_enabled"] = "1";

        for (unsigned int i = 0; i < mShadowSettings->getNumShadowMapsPerLight(); ++i)
            definesWithShadows["shadow_texture_unit_list"] += std::to_string(i) + ",";
        // remove extra comma
        definesWithShadows["shadow_texture_unit_list"] = definesWithShadows["shadow_texture_unit_list"].substr(
            0, definesWithShadows["shadow_texture_unit_list"].length() - 1);

        definesWithShadows["useShadowDebugOverlay"] = settings.mEnableDebugOverlay ? "1" : "0";

        // switch this to reading settings if it's ever exposed to the user
        definesWithShadows["perspectiveShadowMaps"]
            = mShadowSettings->getShadowMapProjectionHint() == ShadowSettings::PERSPECTIVE_SHADOW_MAP ? "1" : "0";

        definesWithShadows["disableNormalOffsetShadows"] = settings.mNormalOffsetDistance == 0.0 ? "1" : "0";

        definesWithShadows["shadowNormalOffset"] = std::to_string(settings.mNormalOffsetDistance);

        definesWithShadows["limitShadowMapDistance"] = settings.mMaximumShadowMapDistance > 0 ? "1" : "0";

        definesWithShadows["softShadows"] = settings.mSoftShadows ? "1" : "0";
        definesWithShadows["shadowMapResolution"] = std::to_string(settings.mShadowMapResolution) + ".0";

        // Compiled in only while indoors (RenderingManager swaps the define at the door): even skipped at run time,
        // the occlusion code cost the receiving shaders 0.3-0.5 ms of GPU time in Balmora.
        // Lamp shadows: 1 indoors, replacing the cascades (and with them the occlusion); 2 outdoors at torch time, on top
        // of the cascades. Compiled in only then.
        const bool lampShadows = settings.mIndoorLampShadows && settings.mEnableIndoorShadows && mIndoorMode;
        definesWithShadows["lampShadows"] = lampShadows ? "1" : (!mIndoorMode && mOutdoorLamps ? "2" : "0");
        definesWithShadows["shadowOcclusion"]
            = settings.mIndoorShadowOcclusion && settings.mEnableIndoorShadows && mIndoorMode && !lampShadows ? "1" : "0";
        const bool outdoorLamps = !mIndoorMode && mOutdoorLamps;
        definesWithShadows["lampStaticShadows"] = (lampShadows && settings.mIndoorLampStaticShadows)
                || (outdoorLamps && settings.mOutdoorLampStaticShadows)
            ? "1"
            : "0";
        definesWithShadows["lampStaticFilter"] = std::to_string(settings.mLampStaticShadowSoftness);
        // Outdoors only, like the occlusion: the sun's height shadow map (MWRender::TerrainHeightShadows).
        definesWithShadows["heightShadows"] = settings.mDistantTerrainShadows && !mIndoorMode ? "1" : "0";

        return definesWithShadows;
    }

    Shader::ShaderManager::DefineMap ShadowManager::getShadowsDisabledDefines()
    {
        Shader::ShaderManager::DefineMap definesWithoutShadows;

        definesWithoutShadows["shadows_enabled"] = "0";

        definesWithoutShadows["shadow_texture_unit_list"] = "";

        definesWithoutShadows["useShadowDebugOverlay"] = "0";

        definesWithoutShadows["perspectiveShadowMaps"] = "0";

        definesWithoutShadows["disableNormalOffsetShadows"] = "0";

        definesWithoutShadows["shadowNormalOffset"] = "0.0";

        definesWithoutShadows["limitShadowMapDistance"] = "0";

        definesWithoutShadows["softShadows"] = "0";
        definesWithoutShadows["shadowMapResolution"] = "1024.0";

        definesWithoutShadows["shadowOcclusion"] = "0";
        definesWithoutShadows["lampShadows"] = "0";
        definesWithoutShadows["lampStaticShadows"] = "0";
        definesWithoutShadows["lampStaticFilter"] = "0";
        definesWithoutShadows["heightShadows"] = "0";

        return definesWithoutShadows;
    }

    void ShadowManager::enableIndoorMode(const Settings::ShadowsCategory& settings)
    {
        // Weather repeats this call every indoor frame.
        if (!mIndoorMode)
            mShadowTechnique->invalidateShadowMaps();
        mIndoorMode = true;
        const bool lampShadows = settings.mEnableIndoorShadows && settings.mIndoorLampShadows;
        mShadowTechnique->setLampMode(lampShadows, true);
        mShadowTechnique->setLampStaticMode(lampShadows && settings.mIndoorLampStaticShadows);
        mShadowTechnique->setOcclusionActive(settings.mEnableIndoorShadows && !lampShadows);
        if (settings.mEnableIndoorShadows)
            mShadowSettings->setCastsShadowTraversalMask(mIndoorShadowCastingMask);
        else
            mShadowTechnique->disableShadows(true);
    }

    void ShadowManager::enableOutdoorMode()
    {
        if (mIndoorMode)
            mShadowTechnique->invalidateShadowMaps();
        mIndoorMode = false;
        mShadowTechnique->setLampMode(mOutdoorLamps, false);
        mShadowTechnique->setLampStaticMode(mOutdoorLamps && mOutdoorLampStatics);
        mShadowTechnique->setOcclusionActive(false);
        if (mEnableShadows)
            mShadowTechnique->enableShadows();
        mShadowSettings->setCastsShadowTraversalMask(mOutdoorShadowCastingMask);
    }
}
