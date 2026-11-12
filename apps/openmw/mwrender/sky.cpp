#include "sky.hpp"

#include <cmath>

#include <osg/Depth>
#include <osg/FrameStamp>
#include <osg/PositionAttitudeTransform>
#include <osg/View>

#include <osgParticle/BoxPlacer>
#include <osgParticle/ModularEmitter>
#include <osgParticle/ModularProgram>
#include <osgParticle/Operator>
#include <osgParticle/ParticleSystemUpdater>

#include <components/settings/values.hpp>

#include <components/sceneutil/controller.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/material.hpp>
#include <components/sceneutil/rtt.hpp>
#include <components/sceneutil/shadow.hpp>
#include <components/sceneutil/visitor.hpp>

#include <components/resource/imagemanager.hpp>
#include <components/resource/scenemanager.hpp>

#include <components/vfs/manager.hpp>

#include <components/misc/resourcehelpers.hpp>
#include <components/stereo/stereomanager.hpp>

#include <components/nifosg/particle.hpp>

#include "../mwworld/datetimemanager.hpp"
#include "../mwworld/weather.hpp"

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "renderbin.hpp"
#include "skyutil.hpp"
#include "util.hpp"
#include "vismask.hpp"

namespace
{
    class WrapAroundOperator : public osgParticle::Operator
    {
    public:
        WrapAroundOperator(osg::Camera* camera, const osg::Vec3& wrapRange)
            : osgParticle::Operator()
            , mCamera(camera)
            , mWrapRange(wrapRange)
            , mHalfWrapRange(mWrapRange / 2.0)
        {
            mPreviousCameraPosition = getCameraPosition();
        }

        osg::Object* cloneType() const override { return nullptr; }

        osg::Object* clone(const osg::CopyOp& op) const override { return nullptr; }

        void operate(osgParticle::Particle* particle, double dt) override {}

        void operateParticles(osgParticle::ParticleSystem* ps, double dt) override
        {
            osg::Vec3 position = getCameraPosition();
            osg::Vec3 positionDifference = position - mPreviousCameraPosition;

            osg::Matrix toWorld, toLocal;

            std::vector<osg::Matrix> worldMatrices = ps->getWorldMatrices();

            if (!worldMatrices.empty())
            {
                toWorld = worldMatrices[0];
                toLocal.invert(toWorld);
            }

            for (int i = 0; i < ps->numParticles(); ++i)
            {
                osgParticle::Particle* p = ps->getParticle(i);
                p->setPosition(toWorld.preMult(p->getPosition()));
                p->setPosition(p->getPosition() - positionDifference);

                for (int j = 0; j < 3; ++j) // wrap-around in all 3 dimensions
                {
                    osg::Vec3 pos = p->getPosition();

                    if (pos[j] < -mHalfWrapRange[j])
                        pos[j] = mHalfWrapRange[j] + fmod(pos[j] - mHalfWrapRange[j], mWrapRange[j]);
                    else if (pos[j] > mHalfWrapRange[j])
                        pos[j] = fmod(pos[j] + mHalfWrapRange[j], mWrapRange[j]) - mHalfWrapRange[j];

                    p->setPosition(pos);
                }

                p->setPosition(toLocal.preMult(p->getPosition()));
            }

            mPreviousCameraPosition = position;
        }

    protected:
        osg::Camera* mCamera;
        osg::Vec3 mPreviousCameraPosition;
        osg::Vec3 mWrapRange;
        osg::Vec3 mHalfWrapRange;

        osg::Vec3 getCameraPosition() { return mCamera->getInverseViewMatrix().getTrans(); }
    };

    // The grass's gust field (TURBOGRASS in the core shader overlay, and wetworld's falling streaks: the same hash,
    // noise, cell sizes, speed and thresholds), so the drops, the streaks and the grass meet the same gust fronts.
    osg::Vec3f gustHash(osg::Vec3f p)
    {
        const auto fract = [](float x) { return x - std::floor(x); };
        p = osg::Vec3f(fract(p.x() * 0.1031f), fract(p.y() * 0.1030f), fract(p.z() * 0.0973f));
        const float d = p * (osg::Vec3f(p.y(), p.x(), p.z()) + osg::Vec3f(33.33f, 33.33f, 33.33f));
        p += osg::Vec3f(d, d, d);
        return osg::Vec3f(fract((p.x() + p.y()) * p.z()), fract((p.x() + p.x()) * p.y()), fract((p.y() + p.x()) * p.x()))
            * 2.f
            - osg::Vec3f(1.f, 1.f, 1.f);
    }

    // Gradient noise, about -0.45..0.45, and its slope along x
    osg::Vec2f gustNoise(const osg::Vec3f& p)
    {
        const osg::Vec3f i(std::floor(p.x()), std::floor(p.y()), std::floor(p.z()));
        const osg::Vec3f f = p - i;
        const auto fade = [](float t) { return t * t * t * (t * (t * 6.f - 15.f) + 10.f); };
        const osg::Vec3f u(fade(f.x()), fade(f.y()), fade(f.z()));
        const float du = 30.f * f.x() * f.x() * (f.x() * (f.x() - 2.f) + 1.f);
        const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
        float n[8], gx[8];
        for (int k = 0; k < 8; ++k)
        {
            const osg::Vec3f o(static_cast<float>(k & 1), static_cast<float>((k >> 1) & 1), static_cast<float>(k >> 2));
            const osg::Vec3f g = gustHash(i + o);
            n[k] = g * (f - o);
            gx[k] = g.x();
        }
        const float value = mix(mix(mix(n[0], n[1], u.x()), mix(n[2], n[3], u.x()), u.y()),
            mix(mix(n[4], n[5], u.x()), mix(n[6], n[7], u.x()), u.y()), u.z());
        const float slope = du * mix(mix(n[1] - n[0], n[3] - n[2], u.y()), mix(n[5] - n[4], n[7] - n[6], u.y()), u.z())
            + mix(mix(mix(gx[0], gx[1], u.x()), mix(gx[2], gx[3], u.x()), u.y()),
                mix(mix(gx[4], gx[5], u.x()), mix(gx[6], gx[7], u.x()), u.y()), u.z());
        return osg::Vec2f(value, slope);
    }

    const osg::Vec2f sWindTo = osg::Vec2f(-0.53f, 0.848f) / osg::Vec2f(-0.53f, 0.848f).length();

    // The gust field's size (local): a noise cell is sGustLength units along the wind and twice that across, the fronts
    // travelling downwind at sGustSpeed. TURBOGRASS drew them 2000 long; the user found the rain sheets that close
    // together too regular ("the pattern is very noticeable", 2026-11-12). Must match the core shader overlay's grass
    // and wetworld (both --gust-scale), so the grass, the streaks and the drops meet the same fronts.
    constexpr double sGustLength = 4000.0;
    constexpr double sGustSpeed = 300.0;
    // A drop's alpha in a sheet: sSheetLow times between fronts, up to sSheetHigh inside one (wetworld --sheet-swing)
    constexpr float sSheetLow = 0.25f;
    constexpr float sSheetHigh = 1.75f;

    // 0 between gusts, 1 in the strongest (as groundcoverBend and wetworld's RainGust)
    float gustAt(const osg::Vec2f& xy, double time, float windSpeed)
    {
        const osg::Vec2f side(-sWindTo.y(), sWindTo.x());
        const float w = std::sqrt(std::clamp(windSpeed, 0.f, 1.f));
        const float storm = std::clamp((windSpeed - 0.2f) / 0.3f, 0.f, 1.f);
        const osg::Vec3f g(static_cast<float>((xy * sWindTo) / sGustLength - time * (sGustSpeed / sGustLength)),
            static_cast<float>((xy * side) / (2.0 * sGustLength)),
            static_cast<float>(time * 0.05));
        const osg::Vec2f n = gustNoise(g);
        const auto smooth = [](float a, float b, float x) {
            const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        };
        const float arriving = smooth(-0.3f, 0.3f, -n.y());
        const float start = 0.07f + (-0.22f - 0.07f) * w - 0.16f * storm;
        const float out = smooth(start, start + 0.28f, n.x());
        const float gustOn = out + (smooth(start, start + 0.08f, n.x()) - out) * arriving;
        return 0.75f * gustOn + 0.25f * smooth(start + 0.08f, start + 0.28f, n.x());
    }

    // The rain per drop (local, after the rain research of 2026-11-07): inside a gust front of the field above a drop
    // leans further (the lean's wind up to 1.6 times) and thickens, between fronts it stands up a little and thins, so
    // a sheet of rain passes with the wave through the grass. Each drop has its own size (set when it is
    // shot): big drops fall faster and straighter, small ones drift with slow eddies (the curl of the same noise, cells
    // of 250 units, changing over about 1.5 s), so the streaks are not glass rods. All of it is coherent in space and
    // time: one wind direction, no random angle per drop (upstream removed that, #8864).
    class RainGustOperator : public osgParticle::Operator
    {
    public:
        RainGustOperator(osg::Camera* camera, const float& baseWindSpeed, const float& rainSpeed)
            : mCamera(camera)
            , mBaseWindSpeed(baseWindSpeed)
            , mRainSpeed(rainSpeed)
        {
        }

        osg::Object* cloneType() const override { return nullptr; }

        osg::Object* clone(const osg::CopyOp& op) const override { return nullptr; }

        void operate(osgParticle::Particle* particle, double dt) override {}

        void operateParticles(osgParticle::ParticleSystem* ps, double dt) override
        {
            // the shaders' clock (osg_SimulationTime), so the drops meet the grass's fronts
            const osg::View* view = mCamera->getView();
            const double time = view && view->getFrameStamp() ? view->getFrameStamp()->getSimulationTime() : 0.0;
            // the sky is camera-relative (its transform drops the translation): world = eye + drop
            const std::vector<osg::Matrix> worldMatrices = ps->getWorldMatrices();
            const osg::Matrix toWorld = worldMatrices.empty() ? osg::Matrix() : worldMatrices[0];
            const osg::Vec3f eye = mCamera->getInverseViewMatrix().getTrans();
            const float base = mBaseWindSpeed;
            const float sheets = 0.8f + 0.2f * std::clamp((base - 0.2f) / 0.3f, 0.f, 1.f);
            const float step = std::min(1.f, static_cast<float>(dt));
            for (int i = 0; i < ps->numParticles(); ++i)
            {
                osgParticle::Particle* p = ps->getParticle(i);
                if (!p->isAlive())
                    continue;
                const osg::Vec3f world = eye + toWorld.preMult(p->getPosition());
                const osg::Vec2f xy(world.x(), world.y());
                const float gust = gustAt(xy, time, base);
                // the drop's size class from its length (RainShooter: 6 to 14 units): 0 fine, 1 big
                const float big = std::clamp((p->getSizeRange().maximum - 6.f) / 8.f, 0.f, 1.f);
                const float lean = std::min(std::atan(1.4f * base * (0.8f + 0.8f * gust)), static_cast<float>(osg::PI_4));
                const float fall = mRainSpeed * (0.85f + 0.3f * big);
                osg::Vec3f target(sWindTo.x() * fall * std::tan(lean) * (1.15f - 0.3f * big),
                    sWindTo.y() * fall * std::tan(lean) * (1.15f - 0.3f * big), -fall);
                // eddies: the curl of the noise, strongest for fine drops and in wind
                const osg::Vec3f e(xy.x() / 250.f, xy.y() / 250.f, static_cast<float>(time / 1.5));
                const float h = 0.05f;
                const float dndx = (gustNoise(e + osg::Vec3f(h, 0, 0)).x() - gustNoise(e - osg::Vec3f(h, 0, 0)).x()) / (2 * h);
                const float dndy = (gustNoise(e + osg::Vec3f(0, h, 0)).x() - gustNoise(e - osg::Vec3f(0, h, 0)).x()) / (2 * h);
                const float swirl = mRainSpeed * (0.05f + 0.12f * std::sqrt(std::clamp(base, 0.f, 1.f))) * (1.2f - big);
                target += osg::Vec3f(dndy, -dndx, 0.f) * swirl;
                // relax towards it: fine drops follow the air within about a quarter second, big ones over 0.6 s
                const float tau = 0.25f + 0.35f * big;
                osg::Vec3f v = p->getVelocity();
                v += (target - v) * std::min(1.f, step / tau);
                p->setVelocity(v);
                const float down = std::max(1.f, -v.z());
                p->setAngle(osg::Vec3f(std::atan(v.y() / down), -std::atan(v.x() / down), 0.f));
                // a quarter between fronts, up to 1.75 times inside them, as wetworld's streaks (the user's pick
                // "stronger"); after WeatherAlphaOperator, which sets the weather's alpha every frame
                const float alpha = std::min(
                    1.f, p->getAlphaRange().maximum * (1.f + (sSheetLow + (sSheetHigh - sSheetLow) * gust - 1.f) * sheets));
                p->setAlphaRange(osgParticle::rangef(alpha, alpha));
            }
        }

    private:
        osg::Camera* mCamera;
        const float& mBaseWindSpeed;
        const float& mRainSpeed;
    };

    class WeatherAlphaOperator : public osgParticle::Operator
    {
    public:
        WeatherAlphaOperator(float& alpha, bool rain)
            : mAlpha(alpha)
            , mIsRain(rain)
        {
        }

        osg::Object* cloneType() const override { return nullptr; }

        osg::Object* clone(const osg::CopyOp& op) const override { return nullptr; }

        void operate(osgParticle::Particle* particle, double dt) override
        {
            constexpr float rainThreshold = 0.6f; // Rain_Threshold?
            float alpha = mIsRain ? mAlpha * rainThreshold : mAlpha;
            particle->setAlphaRange(osgParticle::rangef(alpha, alpha));
        }

    private:
        float& mAlpha;
        bool mIsRain;
    };

    // Updater for alpha value on a node's StateSet. Assumes the node has an existing Material StateAttribute.
    class AlphaFader : public SceneUtil::StateSetUpdater
    {
    public:
        /// @param alpha the variable alpha value is recovered from
        AlphaFader(const float& alpha)
            : mAlpha(alpha)
        {
        }

        void setDefaults(osg::StateSet* stateset) override
        {
            // need to create a deep copy of StateAttributes we will modify
            SceneUtil::Material* mat
                = static_cast<SceneUtil::Material*>(stateset->getAttribute(osg::StateAttribute::MATERIAL));
            stateset->setAttribute(osg::clone(mat, osg::CopyOp::DEEP_COPY_ALL), osg::StateAttribute::ON);
        }

        void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override
        {
            SceneUtil::Material* mat
                = static_cast<SceneUtil::Material*>(stateset->getAttribute(osg::StateAttribute::MATERIAL));
            mat->setDiffuse(osg::Vec4f(0.f, 0.f, 0.f, mAlpha));
        }

    protected:
        const float& mAlpha;
    };

    // Helper for adding AlphaFaders to a subgraph
    class SetupVisitor : public osg::NodeVisitor
    {
    public:
        SetupVisitor(const float& alpha)
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            , mAlpha(alpha)
        {
        }

        void apply(osg::Node& node) override
        {
            if (osg::StateSet* stateset = node.getStateSet())
            {
                if (stateset->getAttribute(osg::StateAttribute::MATERIAL))
                {
                    SceneUtil::CompositeStateSetUpdater* composite = nullptr;
                    osg::Callback* callback = node.getUpdateCallback();

                    while (callback)
                    {
                        composite = dynamic_cast<SceneUtil::CompositeStateSetUpdater*>(callback);
                        if (composite)
                            break;

                        callback = callback->getNestedCallback();
                    }

                    osg::ref_ptr<AlphaFader> alphaFader = new AlphaFader(mAlpha);

                    if (composite)
                        composite->addController(alphaFader);
                    else
                        node.addUpdateCallback(alphaFader);
                }
            }

            traverse(node);
        }

    private:
        const float& mAlpha;
    };

    class SkyRTT : public SceneUtil::RTTNode
    {
    public:
        SkyRTT(osg::Vec2f size, osg::Group* earlyRenderBinRoot)
            : RTTNode(static_cast<int>(size.x()), static_cast<int>(size.y()), 0, false, 1, StereoAwareness::Aware,
                MWRender::shouldAddMSAAIntermediateTarget())
            , mEarlyRenderBinRoot(earlyRenderBinRoot)
        {
            setDepthBufferInternalFormat(GL_DEPTH24_STENCIL8);
        }

        void setDefaults(osg::Camera* camera) override
        {
            camera->setReferenceFrame(osg::Camera::RELATIVE_RF);
            camera->setName("SkyCamera");
            camera->setNodeMask(MWRender::Mask_RenderToTexture);
            camera->setCullMask(MWRender::Mask_Sky);
            camera->addChild(mEarlyRenderBinRoot);
            SceneUtil::ShadowManager::instance().disableShadowsForStateSet(*camera->getOrCreateStateSet());
        }

    private:
        osg::ref_ptr<osg::Group> mEarlyRenderBinRoot;
    };

}

namespace MWRender
{
    SkyManager::SkyManager(osg::Group* parentNode, osg::Group* rootNode, osg::Camera* camera,
        Resource::SceneManager* sceneManager, bool enableSkyRTT)
        : mSceneManager(sceneManager)
        , mCamera(camera)
        , mCloudAnimationTimer(0.f)
        , mStormParticleDirection(MWWorld::Weather::defaultDirection())
        , mStormDirection(MWWorld::Weather::defaultDirection())
        , mCloudBlendFactor(0.f)
        , mCloudSpeed(0.f)
        , mStarsOpacity(0.f)
        , mRainSpeed(0.f)
        , mRainDiameter(0.f)
        , mRainMinHeight(0.f)
        , mRainMaxHeight(0.f)
        , mRainEntranceSpeed(1.f)
        , mRainMaxRaindrops(0)
        , mWindSpeed(0.f)
        , mBaseWindSpeed(0.f)
        , mPrecipitationAlpha(0.f)
        , mTimescaleClouds(Fallback::Map::getBool("Weather_Timescale_Clouds"))
    {
        mSkyRootNode = new CameraRelativeTransform;
        mSkyRootNode->setName("Sky Root");
        mSceneManager->setUpNormalsRTForStateSet(mSkyRootNode->getOrCreateStateSet(), false);
        SceneUtil::ShadowManager::instance().disableShadowsForStateSet(*mSkyRootNode->getOrCreateStateSet());
        parentNode->addChild(mSkyRootNode);

        mEarlyRenderBinRoot = new osg::Group;
        // render before the world is rendered
        mEarlyRenderBinRoot->getOrCreateStateSet()->setRenderBinDetails(RenderBin_Sky, "RenderBin");
        // Prevent unwanted clipping by water reflection camera's clipping plane
        mEarlyRenderBinRoot->getOrCreateStateSet()->setMode(GL_CLIP_PLANE0, osg::StateAttribute::OFF);

        if (enableSkyRTT)
        {
            mSkyRTT = new SkyRTT(Settings::fog().mSkyRttResolution, mEarlyRenderBinRoot);
            mSkyRootNode->addChild(mSkyRTT);
        }

        mSkyNode = new osg::Group;
        mSkyNode->setNodeMask(Mask_Sky);
        mSkyNode->addChild(mEarlyRenderBinRoot);
        mSkyRootNode->addChild(mSkyNode);

        mUnderwaterSwitch = new UnderwaterSwitchCallback(mSkyRootNode);

        mPrecipitationOcclusion = Settings::shaders().mWeatherParticleOcclusion || Settings::shaders().mRainCover;
        mPrecipitationOccluder = std::make_unique<PrecipitationOccluder>(mSkyRootNode, parentNode, rootNode, camera);
    }

    void SkyManager::create()
    {
        assert(!mCreated);

        mAtmosphereDay = mSceneManager->getInstance(Settings::models().mSkyatmosphere.get(), mEarlyRenderBinRoot);
        ModVertexAlphaVisitor modAtmosphere(ModVertexAlphaVisitor::Atmosphere);
        mAtmosphereDay->accept(modAtmosphere);

        mAtmosphereUpdater = new AtmosphereUpdater;
        mAtmosphereDay->addUpdateCallback(mAtmosphereUpdater);

        mAtmosphereNightNode = new osg::PositionAttitudeTransform;
        mAtmosphereNightNode->setNodeMask(0);
        mEarlyRenderBinRoot->addChild(mAtmosphereNightNode);

        osg::ref_ptr<osg::Node> atmosphereNight;
        if (mSceneManager->getVFS()->exists(Settings::models().mSkynight02.get()))
            atmosphereNight = mSceneManager->getInstance(Settings::models().mSkynight02.get(), mAtmosphereNightNode);
        else
            atmosphereNight = mSceneManager->getInstance(Settings::models().mSkynight01.get(), mAtmosphereNightNode);

        ModVertexAlphaVisitor modStars(ModVertexAlphaVisitor::Stars);
        atmosphereNight->accept(modStars);
        mAtmosphereNightUpdater = new AtmosphereNightUpdater(mSceneManager->getImageManager());
        atmosphereNight->addUpdateCallback(mAtmosphereNightUpdater);

        mSun = std::make_unique<Sun>(mEarlyRenderBinRoot, *mSceneManager);
        mSun->setSunglare(mSunglareEnabled);
        mMasser = std::make_unique<Moon>(
            mEarlyRenderBinRoot, *mSceneManager, Fallback::Map::getFloat("Moons_Masser_Size") / 115, Moon::Type_Masser);
        mSecunda = std::make_unique<Moon>(mEarlyRenderBinRoot, *mSceneManager,
            Fallback::Map::getFloat("Moons_Secunda_Size") / 115, Moon::Type_Secunda);

        mCloudNode = new osg::Group;
        mEarlyRenderBinRoot->addChild(mCloudNode);

        mCloudMesh = new osg::PositionAttitudeTransform;
        osg::ref_ptr<osg::Node> cloudMeshChild
            = mSceneManager->getInstance(Settings::models().mSkyclouds.get(), mCloudMesh);
        mCloudUpdater = new CloudUpdater();
        mCloudUpdater->setOpacity(1.f);
        cloudMeshChild->addUpdateCallback(mCloudUpdater);
        mCloudMesh->addChild(cloudMeshChild);

        mNextCloudMesh = new osg::PositionAttitudeTransform;
        osg::ref_ptr<osg::Node> nextCloudMeshChild
            = mSceneManager->getInstance(Settings::models().mSkyclouds.get(), mNextCloudMesh);
        mNextCloudUpdater = new CloudUpdater();
        mNextCloudUpdater->setOpacity(0.f);
        nextCloudMeshChild->addUpdateCallback(mNextCloudUpdater);
        mNextCloudMesh->setNodeMask(0);
        mNextCloudMesh->addChild(nextCloudMeshChild);

        mCloudNode->addChild(mCloudMesh);
        mCloudNode->addChild(mNextCloudMesh);

        ModVertexAlphaVisitor modClouds(ModVertexAlphaVisitor::Clouds);
        mCloudMesh->accept(modClouds);
        mNextCloudMesh->accept(modClouds);

        Shader::ShaderManager::DefineMap defines = {};
        Stereo::shaderStereoDefines(defines);
        auto program = mSceneManager->getShaderManager().getProgram("sky", defines);
        mEarlyRenderBinRoot->getOrCreateStateSet()->addUniform(new osg::Uniform("pass", -1));
        mEarlyRenderBinRoot->getOrCreateStateSet()->setAttributeAndModes(
            program, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);

        osg::ref_ptr<osg::Depth> depth = new SceneUtil::AutoDepth;
        depth->setWriteMask(false);
        mEarlyRenderBinRoot->getOrCreateStateSet()->setAttributeAndModes(depth);
        mEarlyRenderBinRoot->getOrCreateStateSet()->setMode(GL_BLEND, osg::StateAttribute::ON);

        mMoonScriptColor = Fallback::Map::getColour("Moons_Script_Color");

        mCreated = true;
    }

    void SkyManager::createRain()
    {
        if (mRainNode)
            return;

        mRainNode = new osg::Group;

        mRainParticleSystem = new NifOsg::ParticleSystem;
        osg::Vec3 rainRange = osg::Vec3(mRainDiameter, mRainDiameter, (mRainMinHeight + mRainMaxHeight) / 2.f);

        mRainParticleSystem->setParticleAlignment(osgParticle::ParticleSystem::FIXED);
        // Vertical placement with some horizontal compression.
        // Z-down alignment is used so that the UV uses Y-down convention
        mRainParticleSystem->setAlignVectors(osg::Vec3f(0.1f, 0, 0), osg::Vec3f(0, 0, -1.f));

        osg::ref_ptr<osg::StateSet> stateset = mRainParticleSystem->getOrCreateStateSet();

        constexpr VFS::Path::NormalizedView raindropImage("textures/tx_raindrop_01.dds");
        osg::ref_ptr<osg::Texture2D> raindropTex
            = new osg::Texture2D(mSceneManager->getImageManager()->getImage(raindropImage));
        raindropTex->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        raindropTex->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);

        stateset->setTextureAttribute(0, raindropTex);
        stateset->setNestRenderBins(false);
        stateset->setRenderingHint(osg::StateSet::TRANSPARENT_BIN);
        stateset->setMode(GL_CULL_FACE, osg::StateAttribute::OFF);
        stateset->setMode(GL_BLEND, osg::StateAttribute::ON);

        osg::ref_ptr<SceneUtil::Material> mat = new SceneUtil::Material;
        mat->setAmbient(osg::Vec4f(1, 1, 1, 1));
        mat->setDiffuse(osg::Vec4f(1, 1, 1, 1));
        mat->setVertexColorMode(SceneUtil::VertexColorModes::AmbientAndDiffuse);
        stateset->setAttributeAndModes(mat);

        osgParticle::Particle& particleTemplate = mRainParticleSystem->getDefaultParticleTemplate();
        particleTemplate.setSizeRange(osgParticle::rangef(5.f, 15.f));
        particleTemplate.setAlphaRange(osgParticle::rangef(1.f, 1.f));
        particleTemplate.setLifeTime(1);

        osg::ref_ptr<osgParticle::ModularEmitter> emitter = new osgParticle::ModularEmitter;
        emitter->setParticleSystem(mRainParticleSystem);

        osg::ref_ptr<osgParticle::BoxPlacer> placer = new osgParticle::BoxPlacer;
        placer->setXRange(-rainRange.x() / 2, rainRange.x() / 2);
        placer->setYRange(-rainRange.y() / 2, rainRange.y() / 2);
        placer->setZRange(-rainRange.z() / 2, rainRange.z() / 2);
        emitter->setPlacer(placer);
        mPlacer = placer;

        // FIXME: vanilla engine does not use a particle system to handle rain, it uses a NIF-file with 20 raindrops in
        // it. It spawns the (maxRaindrops-getParticleSystem()->numParticles())*dt/rainEntranceSpeed batches every frame
        // (near 1-2). Since the rain is a regular geometry, it produces water ripples, also in theory it can be removed
        // if collides with something.
        osg::ref_ptr<RainCounter> counter = new RainCounter;
        counter->setNumberOfParticlesPerSecondToCreate(mRainMaxRaindrops / mRainEntranceSpeed * 20);
        emitter->setCounter(counter);
        mCounter = counter;

        osg::ref_ptr<RainShooter> shooter = new RainShooter;
        mRainShooter = shooter;
        emitter->setShooter(shooter);

        osg::ref_ptr<osgParticle::ParticleSystemUpdater> updater = new osgParticle::ParticleSystemUpdater;
        updater->addParticleSystem(mRainParticleSystem);

        osg::ref_ptr<osgParticle::ModularProgram> program = new osgParticle::ModularProgram;
        program->addOperator(new WrapAroundOperator(mCamera, rainRange));
        program->addOperator(new WeatherAlphaOperator(mPrecipitationAlpha, true));
        program->addOperator(new RainGustOperator(mCamera, mBaseWindSpeed, mRainSpeed));
        program->setParticleSystem(mRainParticleSystem);
        mRainNode->addChild(program);

        mRainNode->addChild(emitter);
        mRainNode->addChild(mRainParticleSystem);
        mRainNode->addChild(updater);

        // Note: if we ever switch to regular geometry rain, it'll need to use an AlphaFader.
        mRainNode->addCullCallback(mUnderwaterSwitch);
        mRainNode->setNodeMask(Mask_WeatherParticles);

        mRainParticleSystem->setUserValue("simpleLighting", true);
        mRainParticleSystem->setUserValue("particleOcclusion", true);
        mSceneManager->recreateShaders(mRainNode);

        mSkyNode->addChild(mRainNode);
        if (mPrecipitationOcclusion)
            mPrecipitationOccluder->enable();
    }

    void SkyManager::destroyRain()
    {
        if (!mRainNode)
            return;

        mSkyNode->removeChild(mRainNode);
        mRainNode = nullptr;
        mPlacer = nullptr;
        mCounter = nullptr;
        mRainParticleSystem = nullptr;
        mRainShooter = nullptr;
        if (!mKeepCover)
            mPrecipitationOccluder->disable();
    }

    SkyManager::~SkyManager()
    {
        if (mSkyRootNode)
        {
            mSkyRootNode->getParent(0)->removeChild(mSkyRootNode);
            mSkyRootNode = nullptr;
        }
    }

    int SkyManager::getMasserPhase() const
    {
        if (!mCreated)
            return 0;
        return mMasser->getPhaseInt();
    }

    int SkyManager::getSecundaPhase() const
    {
        if (!mCreated)
            return 0;
        return mSecunda->getPhaseInt();
    }

    bool SkyManager::isEnabled()
    {
        return mEnabled;
    }

    bool SkyManager::hasRain() const
    {
        return mRainNode != nullptr;
    }

    bool SkyManager::getRainRipplesEnabled() const
    {
        return mEnabled && mRipplesEnabled;
    }

    float SkyManager::getPrecipitationAlpha() const
    {
        return mPrecipitationAlpha;
    }

    void SkyManager::update(float duration)
    {
        if (!mEnabled)
            return;

        switchUnderwaterRain();

        const MWWorld::DateTimeManager& timeManager = *MWBase::Environment::get().getWorld()->getTimeManager();

        // UV Scroll the clouds
        float cloudDelta = duration * mCloudSpeed / 400.f;
        if (mTimescaleClouds)
            cloudDelta *= timeManager.getGameTimeScale() / 60.f;

        mCloudAnimationTimer += cloudDelta;
        if (mCloudAnimationTimer >= 4.f)
            mCloudAnimationTimer -= 4.f;

        mNextCloudUpdater->setTextureCoord(mCloudAnimationTimer);
        mCloudUpdater->setTextureCoord(mCloudAnimationTimer);

        // morrowind rotates each cloud mesh independently
        osg::Quat rotation;
        rotation.makeRotate(MWWorld::Weather::defaultDirection(), mStormDirection);
        mCloudMesh->setAttitude(rotation);

        if (mNextCloudMesh->getNodeMask())
        {
            rotation.makeRotate(MWWorld::Weather::defaultDirection(), mNextStormDirection);
            mNextCloudMesh->setAttitude(rotation);
        }

        if (mAtmosphereNightNode->getNodeMask() != 0)
        {
            // morrowind rotates the stars counter-clockwise (from player pov) by 360 degrees every 4 days
            const double rollAngle = timeManager.getGameTime() * osg::DegreesToRadians(-360.0) / (3600.0 * 96.0);
            mAtmosphereNightNode->setAttitude(osg::Quat(rollAngle, osg::Vec3f(0, 0, 1)));
        }
        // The cover map and wet actors take the rain's steady lean (the weather's wind, not its gusts): the lee of an
        // awning stays dry and rain blows in under the windward side.
        mRainDirection = osg::Vec3f(0.f, 0.f, -1.f);
        static const bool followsWind = Settings::shaders().mRainCoverFollowsWind;
        if (mRainShooter && followsWind)
        {
            const osg::Vec2f wind = osg::Vec2f(-0.53f, 0.848f) / osg::Vec2f(-0.53f, 0.848f).length();
            const float slope = std::tan(std::min(std::atan(1.4f * mBaseWindSpeed), static_cast<float>(osg::PI_4)));
            mRainDirection = osg::Vec3f(wind.x() * slope, wind.y() * slope, -1.f);
            mRainDirection.normalize();
        }
        mPrecipitationOccluder->setDirection(mRainDirection);
        mPrecipitationOccluder->update();

        // Rain falls along the wind, leaning by its speed as it gusts: the way the grass leans and the water's waves
        // run (TURBOGRASS, Rafael's water: towards -0.53, 0.848). A drop's horizontal speed is the wind's, so it leans
        // atan(1.4 x Weather_*_Wind_Speed) from vertical (rain 0.3: 23 degrees, thunderstorm 0.5: 35), at most 45. Gusts
        // are the engine's wind (8 x that speed, wandering between half and twice it every frame), smoothed over
        // 1.5 s and softened to between 0.7 and 1.4 times the lean's wind.
        if (mRainShooter)
        {
            static const osg::Vec2f windDirection = osg::Vec2f(-0.53f, 0.848f) / osg::Vec2f(-0.53f, 0.848f).length();
            const float gust
                = mBaseWindSpeed > 0.f ? std::clamp(mWindSpeed / (8.f * mBaseWindSpeed), 0.5f, 2.f) : 1.f;
            mGust += (gust - mGust) * std::min(1.f, duration / 1.5f);
            const float lean
                = std::min(std::atan(1.4f * mBaseWindSpeed * std::sqrt(mGust)), static_cast<float>(osg::PI_4));
            const float slope = std::tan(lean);
            mRainShooter->setVelocity(osg::Vec3f(
                windDirection.x() * mRainSpeed * slope, windDirection.y() * mRainSpeed * slope, -mRainSpeed));
            // a streak hangs along -z; turning it about x moves its lower end towards +y, about y towards -x (the
            // other signs crossed the drops with wetworld's streaks in an X)
            mRainShooter->setAngles(
                osg::Vec3f(std::atan(windDirection.y() * slope), -std::atan(windDirection.x() * slope), 0.f));
        }
    }

    void SkyManager::setEnabled(bool enabled)
    {
        if (enabled && !mCreated)
            create();

        const osg::Node::NodeMask mask = enabled ? Mask_Sky : 0u;

        mEarlyRenderBinRoot->setNodeMask(mask);
        mSkyNode->setNodeMask(mask);

        if (!enabled && mParticleNode && mParticleEffect)
        {
            mCurrentParticleEffect.clear();
            mDirtyParticlesEffect = true;
        }

        mEnabled = enabled;
    }

    void SkyManager::setMoonColour(bool red)
    {
        if (!mCreated)
            return;
        mSecunda->setColor(red ? mMoonScriptColor : osg::Vec4f(1, 1, 1, 1));
    }

    void SkyManager::updateRainParameters()
    {
        if (mRainShooter)
        {
            float angle = -std::atan(mWindSpeed / 50.f);
            mRainShooter->setVelocity(osg::Vec3f(0, mRainSpeed * std::sin(angle), -mRainSpeed / std::cos(angle)));
            mRainShooter->setAngle(angle);

            osg::Vec3 rainRange = osg::Vec3(mRainDiameter, mRainDiameter, (mRainMinHeight + mRainMaxHeight) / 2.f);

            mPlacer->setXRange(-rainRange.x() / 2, rainRange.x() / 2);
            mPlacer->setYRange(-rainRange.y() / 2, rainRange.y() / 2);
            mPlacer->setZRange(-rainRange.z() / 2, rainRange.z() / 2);

            mCounter->setNumberOfParticlesPerSecondToCreate(mRainMaxRaindrops / mRainEntranceSpeed * 20);
            mPrecipitationOccluder->updateRange(rainRange);
        }
    }

    void SkyManager::switchUnderwaterRain()
    {
        if (!mRainParticleSystem)
            return;

        bool freeze = mUnderwaterSwitch->isUnderwater();
        mRainParticleSystem->setFrozen(freeze);
    }

    void SkyManager::setWeather(const WeatherResult& weather)
    {
        mStormParticleDirection = weather.mStormParticleDirection;
        if (!mCreated)
            return;

        mRainEntranceSpeed = weather.getRainEntranceSpeed();
        mRainMaxRaindrops = weather.getRainMaxRaindrops();
        mRainDiameter = weather.getRainDiameter();
        mRainMinHeight = weather.getRainMinHeight();
        mRainMaxHeight = weather.getRainMaxHeight();
        mRainSpeed = weather.getRainSpeed();
        mWindSpeed = weather.mWindSpeed;
        mBaseWindSpeed = weather.mBaseWindSpeed;
        mRipplesEnabled = weather.getRipplesEnabled();

        if (mRainEffect != weather.getRainEffect())
        {
            mRainEffect = weather.getRainEffect();
            if (!mRainEffect.empty())
            {
                createRain();
            }
            else
            {
                destroyRain();
            }
        }

        updateRainParameters();

        mIsStorm = weather.getIsStorm();

        if (mIsStorm)
            mStormDirection = weather.mStormDirection;

        if (mDirtyParticlesEffect || mCurrentParticleEffect != weather.getParticleEffect()
            || mParticleOcclusion != weather.getOcclusionEnabled())
        {
            mDirtyParticlesEffect = false;
            mCurrentParticleEffect = weather.getParticleEffect();
            mParticleOcclusion = weather.getOcclusionEnabled();

            // cleanup old particles
            if (mParticleEffect)
            {
                mParticleNode->removeChild(mParticleEffect);
                mParticleEffect = nullptr;
            }

            if (mCurrentParticleEffect.empty())
            {
                if (mParticleNode)
                {
                    mSkyNode->removeChild(mParticleNode);
                    mParticleNode = nullptr;
                }
                if (mRainEffect.empty() && !mKeepCover)
                {
                    mPrecipitationOccluder->disable();
                }
            }
            else
            {
                if (!mParticleNode)
                {
                    mParticleNode = new osg::PositionAttitudeTransform;
                    mParticleNode->addCullCallback(mUnderwaterSwitch);
                    mParticleNode->setNodeMask(Mask_WeatherParticles);
                    mSkyNode->addChild(mParticleNode);
                }

                mParticleEffect = mSceneManager->getInstance(mCurrentParticleEffect, mParticleNode);

                SceneUtil::AssignControllerSourcesVisitor assignVisitor(std::make_shared<SceneUtil::FrameTimeSource>());
                mParticleEffect->accept(assignVisitor);

                SetupVisitor alphaFaderSetupVisitor(mPrecipitationAlpha);
                mParticleEffect->accept(alphaFaderSetupVisitor);

                SceneUtil::FindByClassVisitor findPSVisitor("ParticleSystem");
                mParticleEffect->accept(findPSVisitor);

                const osg::Vec3 defaultWrapRange = osg::Vec3(1024, 1024, 800);

                for (unsigned int i = 0; i < findPSVisitor.mFoundNodes.size(); ++i)
                {
                    osgParticle::ParticleSystem* ps
                        = static_cast<osgParticle::ParticleSystem*>(findPSVisitor.mFoundNodes[i]);

                    osg::ref_ptr<osgParticle::ModularProgram> program = new osgParticle::ModularProgram;
                    if (mParticleOcclusion)
                        program->addOperator(new WrapAroundOperator(mCamera, defaultWrapRange));
                    program->addOperator(new WeatherAlphaOperator(mPrecipitationAlpha, false));
                    program->setParticleSystem(ps);
                    mParticleNode->addChild(program);

                    for (int particleIndex = 0; particleIndex < ps->numParticles(); ++particleIndex)
                    {
                        ps->getParticle(particleIndex)
                            ->setAlphaRange(osgParticle::rangef(mPrecipitationAlpha, mPrecipitationAlpha));
                        ps->getParticle(particleIndex)->update(0, true);
                    }

                    ps->setUserValue("simpleLighting", true);

                    if (mParticleOcclusion)
                        ps->setUserValue("particleOcclusion", true);
                }

                mSceneManager->recreateShaders(mParticleNode);

                if (mPrecipitationOcclusion && mParticleOcclusion)
                {
                    mPrecipitationOccluder->enable();
                    mPrecipitationOccluder->updateRange(defaultWrapRange);
                }
            }
        }

        if (mClouds != weather.mCloudTexture)
        {
            mClouds = weather.mCloudTexture;

            osg::ref_ptr<osg::Texture2D> cloudTex
                = new osg::Texture2D(mSceneManager->getImageManager()->getImage(mClouds));
            cloudTex->setWrap(osg::Texture::WRAP_S, osg::Texture::REPEAT);
            cloudTex->setWrap(osg::Texture::WRAP_T, osg::Texture::REPEAT);

            mCloudUpdater->setTexture(std::move(cloudTex));
        }

        if (mStormDirection != weather.mStormDirection)
            mStormDirection = weather.mStormDirection;

        if (mNextStormDirection != weather.mNextStormDirection)
            mNextStormDirection = weather.mNextStormDirection;

        if (mNextClouds != weather.mNextCloudTexture)
        {
            mNextClouds = weather.mNextCloudTexture;

            if (!mNextClouds.empty())
            {
                osg::ref_ptr<osg::Texture2D> cloudTex
                    = new osg::Texture2D(mSceneManager->getImageManager()->getImage(mNextClouds));
                cloudTex->setWrap(osg::Texture::WRAP_S, osg::Texture::REPEAT);
                cloudTex->setWrap(osg::Texture::WRAP_T, osg::Texture::REPEAT);

                mNextCloudUpdater->setTexture(std::move(cloudTex));
                mNextStormDirection = weather.mStormDirection;
            }
        }

        if (mCloudBlendFactor != weather.mCloudBlendFactor)
        {
            mCloudBlendFactor = std::clamp(weather.mCloudBlendFactor, 0.f, 1.f);

            mCloudUpdater->setOpacity(1.f - mCloudBlendFactor);
            mNextCloudUpdater->setOpacity(mCloudBlendFactor);
            mNextCloudMesh->setNodeMask(mCloudBlendFactor > 0.f ? ~0u : 0);
        }

        if (mCloudColour != weather.mFogColor)
        {
            osg::Vec4f clr(weather.mFogColor);
            clr += osg::Vec4f(0.13f, 0.13f, 0.13f, 0.f);

            mCloudUpdater->setEmissionColor(clr);
            mNextCloudUpdater->setEmissionColor(clr);

            mCloudColour = weather.mFogColor;
        }

        if (mSkyColour != weather.mSkyColor)
        {
            mSkyColour = weather.mSkyColor;

            mAtmosphereUpdater->setEmissionColor(mSkyColour);
            mMasser->setAtmosphereColor(mSkyColour);
            mSecunda->setAtmosphereColor(mSkyColour);
        }

        if (mFogColour != weather.mFogColor)
        {
            mFogColour = weather.mFogColor;
        }

        mCloudSpeed = weather.mCloudSpeed;

        mMasser->adjustTransparency(weather.mGlareView);
        mSecunda->adjustTransparency(weather.mGlareView);

        mSun->setColor(weather.mSunDiscColor);
        mSun->adjustTransparency(weather.mGlareView * weather.mSunDiscColor.a());

        float nextStarsOpacity = weather.mNightFade * weather.mGlareView;

        if (weather.mNight && mStarsOpacity != nextStarsOpacity)
        {
            mStarsOpacity = nextStarsOpacity;

            mAtmosphereNightUpdater->setFade(mStarsOpacity);
        }

        mAtmosphereNightNode->setNodeMask(weather.mNight ? ~0u : 0);
        mPrecipitationAlpha = weather.mPrecipitationAlpha;

        if (mIsStorm && mParticleNode)
        {
            osg::Quat quat;
            quat.makeRotate(weather.getStormParticleRotation(), mStormParticleDirection);
            mParticleNode->setAttitude(quat);
        }
    }

    void SkyManager::setWetness(float wetness)
    {
        // Out of doors the cover map stays on: snow and ash lie for hours after their weather (Devilish Snow and Ash
        // ask for it too), and it is drawn again only when the camera moves. Indoors (sky off) it is off.
        const bool wet = mPrecipitationOcclusion && mEnabled && (Settings::shaders().mRainCover || wetness > 0.01f);
        if (wet == mKeepCover)
            return;
        mKeepCover = wet;
        if (wet)
        {
            mPrecipitationOccluder->enable();
            if (!mPrecipitationOccluder->isActive())
                mPrecipitationOccluder->updateRange(osg::Vec3f(1024, 1024, 800));
        }
        else if (!mRainNode && !mParticleNode)
            mPrecipitationOccluder->disable();
    }

    float SkyManager::getBaseWindSpeed() const
    {
        if (!mCreated)
            return 0.f;

        return mBaseWindSpeed;
    }

    void SkyManager::setSunglare(bool enabled)
    {
        mSunglareEnabled = enabled;

        if (mSun)
            mSun->setSunglare(mSunglareEnabled);
    }

    void SkyManager::sunEnable()
    {
        if (!mCreated)
            return;

        mSun->setVisible(true);
    }

    void SkyManager::sunDisable()
    {
        if (!mCreated)
            return;

        mSun->setVisible(false);
    }

    void SkyManager::setSunDirection(const osg::Vec3f& direction)
    {
        if (!mCreated)
            return;

        mSun->setDirection(direction);
    }

    void SkyManager::setMasserState(const MoonState& state)
    {
        if (!mCreated)
            return;

        mMasser->setState(state);
    }

    void SkyManager::setSecundaState(const MoonState& state)
    {
        if (!mCreated)
            return;

        mSecunda->setState(state);
    }

    void SkyManager::setGlareTimeOfDayFade(float val)
    {
        mSun->setGlareTimeOfDayFade(val);
    }

    void SkyManager::setWaterHeight(float height)
    {
        mUnderwaterSwitch->setWaterLevel(height);
    }

    void SkyManager::listAssetsToPreload(
        std::vector<VFS::Path::Normalized>& models, std::vector<VFS::Path::Normalized>& textures)
    {
        models.push_back(Settings::models().mSkyatmosphere);
        if (mSceneManager->getVFS()->exists(Settings::models().mSkynight02.get()))
            models.push_back(Settings::models().mSkynight02);
        models.push_back(Settings::models().mSkynight01);
        models.push_back(Settings::models().mSkyclouds);

        textures.emplace_back("textures/tx_mooncircle_full_s.dds");
        textures.emplace_back("textures/tx_mooncircle_full_m.dds");

        textures.emplace_back("textures/tx_masser_new.dds");
        textures.emplace_back("textures/tx_masser_one_wax.dds");
        textures.emplace_back("textures/tx_masser_half_wax.dds");
        textures.emplace_back("textures/tx_masser_three_wax.dds");
        textures.emplace_back("textures/tx_masser_one_wan.dds");
        textures.emplace_back("textures/tx_masser_half_wan.dds");
        textures.emplace_back("textures/tx_masser_three_wan.dds");
        textures.emplace_back("textures/tx_masser_full.dds");

        textures.emplace_back("textures/tx_secunda_new.dds");
        textures.emplace_back("textures/tx_secunda_one_wax.dds");
        textures.emplace_back("textures/tx_secunda_half_wax.dds");
        textures.emplace_back("textures/tx_secunda_three_wax.dds");
        textures.emplace_back("textures/tx_secunda_one_wan.dds");
        textures.emplace_back("textures/tx_secunda_half_wan.dds");
        textures.emplace_back("textures/tx_secunda_three_wan.dds");
        textures.emplace_back("textures/tx_secunda_full.dds");

        textures.emplace_back("textures/tx_sun_05.dds");
        textures.emplace_back("textures/tx_sun_flash_grey_05.dds");

        textures.emplace_back("textures/tx_raindrop_01.dds");
    }

    void SkyManager::setWaterEnabled(bool enabled)
    {
        mUnderwaterSwitch->setEnabled(enabled);
    }
}
