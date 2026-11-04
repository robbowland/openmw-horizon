#include "terrainheightshadows.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <array>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string>

#include <osg/Camera>
#include <osg/ColorMask>
#include <osg/Depth>
#include <osg/Image>
#include <osg/Program>
#include <osg/Shader>
#include <osg/Texture2D>

#include <components/debug/debuglog.hpp>
#include <components/esm/esmterrain.hpp>
#include <components/esm/exteriorcelllocation.hpp>
#include <components/esm/util.hpp>
#include <components/esm3/loadland.hpp>
#include <components/esmterrain/storage.hpp>
#include <components/sceneutil/stateupdater.hpp>
#include <components/sceneutil/workqueue.hpp>
#include <components/settings/values.hpp>

#include "terrainstorage.hpp"
#include "vismask.hpp"

namespace MWRender
{
    using Packed = std::vector<std::uint16_t>;

    namespace
    {
        // Texels a side, a texel per land vertex: 1024 * 128 units, 16 Morrowind cells.
        constexpr int sSize = 1024;
        // Land vertices a cell, without the edge it shares with the next cell.
        constexpr int sCellVertices = ESM::Land::LAND_SIZE - 1;
        // A new grid once the player is this many texels from the current one's centre.
        constexpr int sRecentre = sSize / 8;
        // A new sweep once the sun has turned this far (about every 1-2 s at the default time scale).
        const float sTurnCos = std::cos(osg::DegreesToRadians(0.1f));
        // The soft edge: the shadow of a sun this much lower and this much higher.
        const float sPenumbra = osg::DegreesToRadians(1.f);
        // A new sweep reaches the texture this many rows a frame, not all at once (a 1 ms spike).
        constexpr int sSlabRows = sSize / 16;
        // The objects are captured this many frames after a new grid shows (the paged objects around it loaded), a
        // tile of this many texels a side every other frame: all at once is a hitch of a second.
        constexpr int sCaptureDelay = 30;
        constexpr int sTile = 256;
        constexpr int sTiles = sSize / sTile;
        // The capture looks down from this height over this depth; where it sees nothing it keeps the clear height.
        constexpr float sCaptureTop = 40000.f;
        constexpr float sCaptureDepth = 48000.f;
        constexpr float sCaptureClear = -1e6f;
        constexpr float sNothing = -std::numeric_limits<float>::max();
        // The sky light: for eight directions, which of these elevations (degrees) the land and objects block, a ground
        // texel counted as blocked when the rays arriving pass this far above it.
        constexpr std::array<float, 4> sSkyElevations = { 10.f, 25.f, 45.f, 65.f };
        constexpr int sSkyDirections = 8;
        constexpr float sSkyBias = 64.f;
        // QA: OPENMW_HEIGHT_SHADOWS_RESWEEP=1 sweeps (and uploads) again whenever the last sweep is done, the worst
        // case of a turning sun.
        const bool sResweep = std::getenv("OPENMW_HEIGHT_SHADOWS_RESWEEP") != nullptr;

        int floorDiv(int value, int divisor)
        {
            return value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor);
        }

        float getSpacing(ESM::RefId worldspace)
        {
            return static_cast<float>(ESM::getCellSize(worldspace)) / sCellVertices;
        }


        class CaptureDone : public osg::Camera::DrawCallback
        {
        public:
            explicit CaptureDone(std::atomic_bool& done)
                : mDone(done)
            {
            }

            void operator()(osg::RenderInfo& /*renderInfo*/) const override { mDone = true; }

        private:
            std::atomic_bool& mDone;
        };
    }

    /// Uploads a texture's data whole on creation, and a new sweep's a slab of rows a frame.
    class HeightShadowUpload : public osg::Texture2D::SubloadCallback
    {
    public:
        explicit HeightShadowUpload(std::shared_ptr<const Packed> data)
            : mData(std::move(data))
        {
        }

        void load(const osg::Texture2D& /*texture*/, osg::State& /*state*/) const override
        {
            std::lock_guard lock(mMutex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA16, 2 * sSize, sSize, 0, GL_RGBA, GL_UNSIGNED_SHORT, mData->data());
            mNextRow = sSize;
        }

        void subload(const osg::Texture2D& /*texture*/, osg::State& state) const override
        {
            std::lock_guard lock(mMutex);
            if (mNextRow >= sSize)
                return;
            // applied once per camera: a slab a frame
            const unsigned int frame = state.getFrameStamp() ? state.getFrameStamp()->getFrameNumber() : 0;
            if (frame == mLastFrame)
                return;
            mLastFrame = frame;
            const int rows = std::min(sSlabRows, sSize - mNextRow);
            // the shadows' half; the sky's changes only with the grid (a new texture)
            glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 2 * sSize);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, mNextRow, sSize, rows, GL_RGBA, GL_UNSIGNED_SHORT,
                mData->data() + static_cast<std::size_t>(4) * mNextRow * 2 * sSize);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            mNextRow += rows;
        }

        void update(std::shared_ptr<const Packed> data)
        {
            std::lock_guard lock(mMutex);
            mData = std::move(data);
            mNextRow = 0;
        }

    private:
        mutable std::mutex mMutex;
        mutable std::shared_ptr<const Packed> mData;
        mutable int mNextRow = sSize;
        mutable unsigned int mLastFrame = ~0u;
    };

    class HeightShadowWork : public SceneUtil::WorkItem
    {
    public:
        HeightShadowWork(TerrainStorage* storage, ESM::RefId worldspace, osg::Vec2i origin,
            std::shared_ptr<const std::vector<float>> heights, std::shared_ptr<const std::vector<float>> objects,
            std::shared_ptr<const std::vector<float>> depth, std::shared_ptr<const std::vector<float>> sky,
            const osg::Vec3f& towardsSun, bool withSky)
            : mStorage(storage)
            , mWorldspace(worldspace)
            , mOrigin(origin)
            , mTowardsSun(towardsSun)
            , mWithSky(withSky)
            , mHeights(std::move(heights))
            , mObjects(std::move(objects))
            , mDepth(std::move(depth))
            , mSky(std::move(sky))
        {
        }

        void doWork() override
        {
            const auto start = std::chrono::steady_clock::now();
            const bool newHeights = !mHeights;
            if (newHeights)
                mHeights = buildHeights();
            if (mDepth)
                mObjects = objectHeights();
            if (mWithSky && (newHeights || mDepth || !mSky))
            {
                mSky = skyVisibility();
                mSkyChanged = true;
            }
            sweep();
            Log(Debug::Verbose) << "Distant terrain shadows: " << (newHeights ? "grid and sweep" : "sweep")
                                << (mObjects ? " with objects" : "") << " at " << mOrigin.x() << ", " << mOrigin.y()
                                << " in "
                                << std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                                       .count()
                                << " ms, heights " << mZRange.x() << " to " << mZRange.y();
        }

        TerrainStorage* const mStorage;
        const ESM::RefId mWorldspace;
        const osg::Vec2i mOrigin;
        const osg::Vec3f mTowardsSun;
        const bool mWithSky;
        std::shared_ptr<const std::vector<float>> mHeights;
        std::shared_ptr<const std::vector<float>> mObjects;
        std::shared_ptr<const std::vector<float>> mDepth;
        // the share of the sky each ground texel sees (1 open)
        std::shared_ptr<const std::vector<float>> mSky;
        bool mSkyChanged = false;
        std::shared_ptr<const Packed> mPacked;
        osg::Vec2f mZRange;

    private:
        std::shared_ptr<const std::vector<float>> buildHeights() const
        {
            auto heights = std::make_shared<std::vector<float>>(
                static_cast<std::size_t>(sSize) * sSize, static_cast<float>(ESM::Land::DEFAULT_HEIGHT));
            const int firstX = floorDiv(mOrigin.x(), sCellVertices);
            const int lastX = floorDiv(mOrigin.x() + sSize - 1, sCellVertices);
            const int firstY = floorDiv(mOrigin.y(), sCellVertices);
            const int lastY = floorDiv(mOrigin.y() + sSize - 1, sCellVertices);
            for (int cellY = firstY; cellY <= lastY; ++cellY)
                for (int cellX = firstX; cellX <= lastX; ++cellX)
                {
                    const auto land = mStorage->getLand(ESM::ExteriorCellLocation(cellX, cellY, mWorldspace));
                    const ESM::LandData* data = land ? land->getData(ESM::Land::DATA_VHGT) : nullptr;
                    if (data == nullptr)
                        continue;
                    const int landSize = data->getLandSize();
                    const std::span<const float> landHeights = data->getHeights();
                    for (int vertexY = 0; vertexY < sCellVertices; ++vertexY)
                    {
                        const int y = cellY * sCellVertices + vertexY - mOrigin.y();
                        if (y < 0 || y >= sSize)
                            continue;
                        for (int vertexX = 0; vertexX < sCellVertices; ++vertexX)
                        {
                            const int x = cellX * sCellVertices + vertexX - mOrigin.x();
                            if (x >= 0 && x < sSize)
                                (*heights)[y * sSize + x] = landHeights[vertexY * landSize + vertexX];
                        }
                    }
                }
            return heights;
        }

        // The tops of the objects seen from above (the capture's heights; the clear height where there is none).
        std::shared_ptr<const std::vector<float>> objectHeights() const
        {
            auto objects = std::make_shared<std::vector<float>>(mDepth->size());
            std::size_t covered = 0;
            float top = sNothing;
            for (std::size_t i = 0; i < mDepth->size(); ++i)
            {
                const bool seen = (*mDepth)[i] > sCaptureClear * 0.5f;
                (*objects)[i] = seen ? (*mDepth)[i] : sNothing;
                covered += seen;
                top = std::max(top, (*objects)[i]);
            }
            Log(Debug::Verbose) << "Distant terrain shadows: objects over " << covered << " of " << mDepth->size()
                                << " texels, the highest at " << top;
            return objects;
        }

        // For each texel, the highest rays over it from the land and objects before it on the path of light coming
        // from `towards` (not its own: a wall is not shaded by its own roof): from the edge the light comes in at, a
        // line of texels at a time along the light's major axis.
        void sweepReceivers(const std::vector<float>& tops, osg::Vec3f towards, std::vector<float>& receivers) const
        {
            receivers.assign(tops.size(), sNothing);
            towards.normalize();
            const float horizontal = std::hypot(towards.x(), towards.y());
            if (towards.z() <= 0.f || horizontal <= 1e-4f)
                return;
            const float travelX = -towards.x() / horizontal;
            const float travelY = -towards.y() / horizontal;
            const bool xMajor = std::abs(travelX) >= std::abs(travelY);
            const float major = xMajor ? travelX : travelY;
            const float minorStep = (xMajor ? travelY : travelX) / std::abs(major);
            const int sign = major > 0.f ? 1 : -1;
            const float fall
                = getSpacing(mWorldspace) * std::sqrt(1.f + minorStep * minorStep) * towards.z() / horizontal;
            const auto index = [xMajor](int majorIndex, int minorIndex) {
                return xMajor ? minorIndex * sSize + majorIndex : majorIndex * sSize + minorIndex;
            };
            // the highest rays leaving each texel: its own top or the rays arriving
            std::vector<float> rays = tops;
            const int first = sign > 0 ? 0 : sSize - 1;
            for (int step = 1; step < sSize; ++step)
            {
                const int line = first + sign * step;
                const int previous = line - sign;
                for (int minor = 0; minor < sSize; ++minor)
                {
                    const float from = minor - minorStep;
                    const int from0 = static_cast<int>(std::floor(from));
                    const float weight = from - from0;
                    const int from1 = weight > 0.f ? from0 + 1 : from0;
                    // light from beyond the grid: nothing there casts
                    if (from0 < 0 || from1 >= sSize)
                        continue;
                    const int a = index(previous, from0);
                    const int b = index(previous, from1);
                    const int i = index(line, minor);
                    const float arriving = rays[a] + (rays[b] - rays[a]) * weight - fall;
                    receivers[i] = arriving;
                    rays[i] = std::max(rays[i], arriving);
                }
            }
        }

        static osg::Vec3f direction(float azimuth, float elevation)
        {
            return osg::Vec3f(std::cos(azimuth) * std::cos(elevation), std::sin(azimuth) * std::cos(elevation),
                std::sin(elevation));
        }

        std::vector<float> landAndObjects() const
        {
            std::vector<float> all = *mHeights;
            if (mObjects)
                for (std::size_t i = 0; i < all.size(); ++i)
                    all[i] = std::max(all[i], (*mObjects)[i]);
            return all;
        }

        // The share of a uniform sky a level ground texel sees: in each of eight directions the highest of the sample
        // elevations the land and objects before it block (cos^2 of it is what the sky above it gives a level surface),
        // averaged.
        std::shared_ptr<const std::vector<float>> skyVisibility() const
        {
            const std::vector<float>& ground = *mHeights;
            const std::vector<float> all = landAndObjects();
            auto visible = std::make_shared<std::vector<float>>(ground.size(), 0.f);
            std::vector<int> blocked(ground.size());
            std::vector<float> receivers;
            std::array<float, sSkyElevations.size() + 1> share;
            share[0] = 1.f;
            for (std::size_t k = 0; k < sSkyElevations.size(); ++k)
            {
                const float c = std::cos(osg::DegreesToRadians(sSkyElevations[k]));
                share[k + 1] = c * c;
            }
            for (int d = 0; d < sSkyDirections; ++d)
            {
                const float azimuth = 2.f * osg::PIf * d / sSkyDirections;
                std::fill(blocked.begin(), blocked.end(), 0);
                for (std::size_t k = 0; k < sSkyElevations.size(); ++k)
                {
                    sweepReceivers(all, direction(azimuth, osg::DegreesToRadians(sSkyElevations[k])), receivers);
                    for (std::size_t i = 0; i < ground.size(); ++i)
                        if (receivers[i] > ground[i] + sSkyBias)
                            blocked[i] = static_cast<int>(k) + 1;
                }
                for (std::size_t i = 0; i < ground.size(); ++i)
                    (*visible)[i] += share[blocked[i]] / sSkyDirections;
            }
            return visible;
        }

        // Left half, RGBA: the land's rays for the sun a degree lower and higher, then the land's and objects'.
        // Right half: the sky's share and the ground's height.
        void sweep()
        {
            const std::vector<float>& heights = *mHeights;
            const std::vector<float> all = landAndObjects();

            osg::Vec3f sun = mTowardsSun;
            sun.normalize();
            const float azimuth = std::atan2(sun.y(), sun.x());
            const float elevation = std::asin(std::clamp(sun.z(), -1.f, 1.f));
            const osg::Vec3f upper = direction(azimuth, std::max(0.001f, elevation - sPenumbra));
            const osg::Vec3f lower = direction(azimuth, std::min(osg::PI_2f - 0.01f, elevation + sPenumbra));

            std::vector<float> channels[4];
            sweepReceivers(heights, upper, channels[0]);
            sweepReceivers(heights, lower, channels[1]);
            if (mObjects)
            {
                sweepReceivers(all, upper, channels[2]);
                sweepReceivers(all, lower, channels[3]);
            }
            else
            {
                channels[2] = channels[0];
                channels[3] = channels[1];
            }

            // The range depends on the grid only: a new sweep of it can reach the texture a slab at a time.
            const auto [lowest, highest] = std::minmax_element(all.begin(), all.end());
            mZRange = osg::Vec2f(*lowest, std::max(*highest, *lowest + 1.f));
            const float scale = 65535.f / (mZRange.y() - mZRange.x());
            const auto encode = [&](float height) {
                return static_cast<std::uint16_t>(std::lround(std::clamp((height - mZRange.x()) * scale, 0.f, 65535.f)));
            };
            auto packed = std::make_shared<Packed>(heights.size() * 8);
            for (int y = 0; y < sSize; ++y)
                for (int x = 0; x < sSize; ++x)
                {
                    const std::size_t i = static_cast<std::size_t>(y) * sSize + x;
                    std::uint16_t* left = packed->data() + (static_cast<std::size_t>(y) * 2 * sSize + x) * 4;
                    for (int c = 0; c < 4; ++c)
                        left[c] = encode(channels[c][i]);
                    std::uint16_t* right = left + static_cast<std::size_t>(sSize) * 4;
                    right[0] = static_cast<std::uint16_t>(std::lround(std::clamp(mSky ? (*mSky)[i] : 1.f, 0.f, 1.f) * 65535.f));
                    right[1] = encode(heights[i]);
                }
            mPacked = std::move(packed);
        }
    };

    TerrainHeightShadows::TerrainHeightShadows(SceneUtil::SharedUniformStateUpdater* uniforms, int textureUnit,
        SceneUtil::WorkQueue* workQueue, TerrainStorage* storage, osg::Group* sceneRoot)
        : mUniforms(uniforms)
        , mWorkQueue(workQueue)
        , mStorage(storage)
    {
        mUniforms->enableHeightShadows(textureUnit);

        // The objects seen from straight above over the grid, their surfaces' heights in a float colour buffer (a
        // depth-only framebuffer is unsupported on macOS): a camera rendered once per grid.
        mCaptureImage = new osg::Image;
        mCaptureImage->allocateImage(sTile, sTile, 1, GL_RED, GL_FLOAT);
        mCaptureImage->setInternalTextureFormat(GL_R32F);
        mCapture = new osg::Camera;
        mCapture->setName("DistantTerrainShadowsObjects");
        mCapture->setRenderOrder(osg::Camera::PRE_RENDER);
        mCapture->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
        // the main view's level of detail and paged object chunks
        mCapture->setReferenceFrame(osg::Camera::ABSOLUTE_RF_INHERIT_VIEWPOINT);
        mCapture->setViewport(0, 0, sTile, sTile);
        mCapture->setClearMask(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        mCapture->setClearColor(osg::Vec4f(sCaptureClear, 0.f, 0.f, 1.f));
        mCapture->setClearDepth(1.0);
        mCapture->setImplicitBufferAttachmentMask(
            osg::Camera::IMPLICIT_DEPTH_BUFFER_ATTACHMENT, osg::Camera::IMPLICIT_DEPTH_BUFFER_ATTACHMENT);
        mCapture->setComputeNearFarMode(osg::CullSettings::DO_NOT_COMPUTE_NEAR_FAR);
        // objects under about 256 units across (two texels) do not shade a texel's worth of land
        mCapture->setCullingMode(osg::CullSettings::VIEW_FRUSTUM_CULLING | osg::CullSettings::SMALL_FEATURE_CULLING);
        mCapture->setSmallFeatureCullingPixelSize(2.f);
        mCapture->setCullMask(Mask_Scene | Mask_Object | Mask_Static);
        mCapture->attach(osg::Camera::COLOR_BUFFER, mCaptureImage.get());
        mCapture->setFinalDrawCallback(new CaptureDone(mCaptureDone));

        osg::StateSet* stateset = mCapture->getOrCreateStateSet();
        osg::ref_ptr<osg::Program> program = new osg::Program;
        // looking straight down from sCaptureTop: a vertex's height is the top plus its view-space z. Alpha tested
        // on the diffuse map like the shadow maps: leaves cast, translucent walls and smoke do not.
        program->addShader(new osg::Shader(osg::Shader::VERTEX,
            "#version 120\nvarying float height;\nvoid main()\n{\n    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;\n"
            "    height = "
                + std::to_string(sCaptureTop)
                + " + viewPos.z;\n    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
                  "    gl_Position = gl_ProjectionMatrix * viewPos;\n}\n"));
        program->addShader(new osg::Shader(osg::Shader::FRAGMENT,
            "#version 120\nvarying float height;\nuniform sampler2D diffuseMap;\nvoid main()\n{\n"
            "    if (texture2D(diffuseMap, gl_TexCoord[0].xy).a < 0.5)\n        discard;\n"
            "    gl_FragColor = vec4(height, 0.0, 0.0, 1.0);\n}\n"));
        const auto forced = osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED;
        stateset->setAttributeAndModes(program, forced);
        stateset->setAttributeAndModes(new osg::Depth(osg::Depth::LESS, 0.0, 1.0), forced);
        stateset->setAttributeAndModes(new osg::ColorMask(true, true, true, true), forced);
        stateset->setMode(GL_CULL_FACE, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);
        stateset->setMode(GL_BLEND, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);

        mCapture->addChild(sceneRoot);
        mCapture->setNodeMask(0);
        sceneRoot->getParent(0)->addChild(mCapture);
    }

    TerrainHeightShadows::~TerrainHeightShadows()
    {
        if (mWork)
            mWork->waitTillDone();
        for (osg::Group* parent : mCapture->getParents())
            parent->removeChild(mCapture);
    }

    void TerrainHeightShadows::update(
        const osg::Vec3f& playerPos, const osg::Vec3f& towardsSun, bool exterior, ESM::RefId worldspace)
    {
        if (mWork && mWork->isDone())
            applyResult();
        if (mCapturing)
            stepCapture();

        // Shown only around the grid's centre: after a long jump the old grid would shade the wrong land.
        bool current = false;
        if (exterior && !ESM::isEsm4Ext(worldspace))
        {
            const float spacing = getSpacing(worldspace);
            const osg::Vec2i origin(static_cast<int>(std::floor(playerPos.x() / spacing)) - sSize / 2,
                static_cast<int>(std::floor(playerPos.y() / spacing)) - sSize / 2);
            current = mHeights && worldspace == mWorldspace && std::abs(origin.x() - mOrigin.x()) <= sRecentre
                && std::abs(origin.y() - mOrigin.y()) <= sRecentre;
            osg::Vec3f sun = towardsSun;
            sun.normalize();
            if (!mWork)
            {
                if (!current)
                    schedule(origin, worldspace, sun, nullptr, nullptr, nullptr, nullptr);
                else if (mCaptureDepth)
                {
                    schedule(mOrigin, worldspace, sun, mHeights, nullptr, std::move(mCaptureDepth), nullptr);
                    mObjectsScheduled = true;
                }
                else if (sResweep || sun * mTowardsSun < sTurnCos)
                    schedule(mOrigin, worldspace, sun, mHeights, mObjects, nullptr, mSky);
            }
            if (current && !mObjects && !mObjectsScheduled && !mCaptureDepth && !mCapturing
                && ++mFramesSinceGrid > sCaptureDelay)
                startCapture();
        }
        mUniforms->setHeightShadows(
            mTexture, mTransform, current ? mZRange : osg::Vec2f(), Settings::shadows().mDistantSkyOcclusion);
    }

    void TerrainHeightShadows::schedule(osg::Vec2i origin, ESM::RefId worldspace, const osg::Vec3f& towardsSun,
        std::shared_ptr<const std::vector<float>> heights, std::shared_ptr<const std::vector<float>> objects,
        std::shared_ptr<const std::vector<float>> depth, std::shared_ptr<const std::vector<float>> sky)
    {
        mWork = std::make_shared<HeightShadowWork>(mStorage, worldspace, origin, std::move(heights),
            std::move(objects), std::move(depth), std::move(sky), towardsSun,
            Settings::shadows().mDistantSkyOcclusion > 0.f);
        mWorkQueue->addWorkItem(mWork);
    }

    void TerrainHeightShadows::applyResult()
    {
        const std::shared_ptr<HeightShadowWork> work = std::move(mWork);
        const bool newGrid = !mTexture || work->mOrigin != mOrigin || work->mWorldspace != mWorldspace;
        if (newGrid)
        {
            mObjects = nullptr;
            mSky = nullptr;
            mCaptureDepth = nullptr;
            mObjectsScheduled = false;
            mFramesSinceGrid = 0;
        }
        mHeights = work->mHeights;
        if (work->mObjects)
            mObjects = work->mObjects;
        mSky = work->mSky;
        mOrigin = work->mOrigin;
        mWorldspace = work->mWorldspace;
        mTowardsSun = work->mTowardsSun;

        // The same grid and range: the new sweep goes up a slab at a time. Otherwise a new texture, uploaded whole
        // (the stateset being drawn keeps the old one until its next update).
        if (!newGrid && !work->mSkyChanged && work->mZRange == mZRange)
        {
            mUpload->update(work->mPacked);
            return;
        }
        mUpload = new HeightShadowUpload(work->mPacked);
        mTexture = new osg::Texture2D;
        mTexture->setTextureSize(2 * sSize, sSize);
        mTexture->setInternalFormat(GL_RGBA16);
        mTexture->setSourceFormat(GL_RGBA);
        mTexture->setSourceType(GL_UNSIGNED_SHORT);
        mTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
        mTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        mTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setResizeNonPowerOfTwoHint(false);
        mTexture->setSubloadCallback(mUpload);

        // world xy to uv: texel i is land vertex mOrigin + i
        const float spacing = getSpacing(mWorldspace);
        const float scale = 1.f / (spacing * sSize);
        mTransform = osg::Vec4f(scale, scale, (0.5f - mOrigin.x()) / sSize, (0.5f - mOrigin.y()) / sSize);
        mZRange = work->mZRange;
    }

    void TerrainHeightShadows::startCapture()
    {
        mCaptureOrigin = mOrigin;
        mCaptureTops = std::make_shared<std::vector<float>>(static_cast<std::size_t>(sSize) * sSize, sCaptureClear);
        mCaptureTile = 0;
        mCapturing = true;
        renderTile();
    }

    void TerrainHeightShadows::renderTile()
    {
        // looking down on the grid's centre; texel i is at land vertex mOrigin + i
        const float spacing = getSpacing(mWorldspace);
        const float half = spacing * sSize / 2.f;
        const float span = spacing * sTile;
        const osg::Vec3d centre(
            (mCaptureOrigin.x() - 0.5f) * spacing + half, (mCaptureOrigin.y() - 0.5f) * spacing + half, 0.0);
        const float left = -half + (mCaptureTile % sTiles) * span;
        const float bottom = -half + (mCaptureTile / sTiles) * span;
        mCapture->setProjectionMatrixAsOrtho(left, left + span, bottom, bottom + span, 0.0, sCaptureDepth);
        mCapture->setViewMatrixAsLookAt(
            osg::Vec3d(centre.x(), centre.y(), sCaptureTop), centre, osg::Vec3d(0.0, 1.0, 0.0));
        mCaptureDone = false;
        mCapture->setNodeMask(Mask_RenderToTexture);
    }

    void TerrainHeightShadows::stepCapture()
    {
        // culled for one frame only, then drawn: the image is not written again while it is read
        if (mCapture->getNodeMask() != 0)
        {
            mCapture->setNodeMask(0);
            return;
        }
        if (!mCaptureDone)
            return;
        if (mCaptureOrigin != mOrigin)
        {
            mCapturing = false;
            mCaptureTops = nullptr;
            return;
        }
        const auto* tops = reinterpret_cast<const float*>(mCaptureImage->data());
        const int x = (mCaptureTile % sTiles) * sTile;
        const int y = (mCaptureTile / sTiles) * sTile;
        for (int row = 0; row < sTile; ++row)
            std::copy(tops + row * sTile, tops + (row + 1) * sTile,
                mCaptureTops->begin() + static_cast<std::ptrdiff_t>(y + row) * sSize + x);
        if (++mCaptureTile < sTiles * sTiles)
        {
            renderTile();
            return;
        }
        mCapturing = false;
        mCaptureDepth = std::move(mCaptureTops);
    }
}
