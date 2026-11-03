#include "terrainheightshadows.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include <osg/Image>
#include <osg/Texture2D>

#include <components/debug/debuglog.hpp>
#include <components/esm/esmterrain.hpp>
#include <components/esm/exteriorcelllocation.hpp>
#include <components/esm/util.hpp>
#include <components/esm3/loadland.hpp>
#include <components/esmterrain/storage.hpp>
#include <components/sceneutil/stateupdater.hpp>
#include <components/sceneutil/workqueue.hpp>

#include "terrainstorage.hpp"

namespace MWRender
{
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
        // QA: OPENMW_HEIGHT_SHADOWS_RESWEEP=1 sweeps (and uploads) again whenever the last sweep is done, the worst
        // case of a turning sun.
        const bool sResweep = std::getenv("OPENMW_HEIGHT_SHADOWS_RESWEEP") != nullptr;

        int floorDiv(int value, int divisor)
        {
            return value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor);
        }
    }

    class HeightShadowWork : public SceneUtil::WorkItem
    {
    public:
        HeightShadowWork(TerrainStorage* storage, ESM::RefId worldspace, osg::Vec2i origin,
            std::shared_ptr<const std::vector<float>> heights, const osg::Vec3f& towardsSun)
            : mStorage(storage)
            , mWorldspace(worldspace)
            , mOrigin(origin)
            , mTowardsSun(towardsSun)
            , mHeights(std::move(heights))
        {
        }

        void doWork() override
        {
            const auto start = std::chrono::steady_clock::now();
            const bool newHeights = !mHeights;
            if (newHeights)
                mHeights = buildHeights();
            sweep();
            Log(Debug::Verbose) << "Distant terrain shadows: " << (newHeights ? "grid and sweep" : "sweep") << " at "
                                << mOrigin.x() << ", " << mOrigin.y() << " in "
                                << std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                                       .count()
                                << " ms, heights " << mZRange.x() << " to " << mZRange.y();
        }

        TerrainStorage* const mStorage;
        const ESM::RefId mWorldspace;
        const osg::Vec2i mOrigin;
        const osg::Vec3f mTowardsSun;
        std::shared_ptr<const std::vector<float>> mHeights;
        osg::ref_ptr<osg::Image> mImage;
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

        // The highest sun rays over each texel, for the sun a degree lower (upper) and higher (lower): from the edge
        // the light comes in at, a line of texels at a time along the light's major axis, each texel takes the higher
        // of its land and the rays over the texel before it on the light's path, lowered by the fall over one step.
        void sweep()
        {
            const std::vector<float>& heights = *mHeights;
            std::vector<float> upper = heights;
            std::vector<float> lower = heights;
            osg::Vec3f towardsSun = mTowardsSun;
            towardsSun.normalize();
            const float horizontal = std::hypot(towardsSun.x(), towardsSun.y());
            if (towardsSun.z() > 0.f && horizontal > 1e-4f)
            {
                const float travelX = -towardsSun.x() / horizontal;
                const float travelY = -towardsSun.y() / horizontal;
                const bool xMajor = std::abs(travelX) >= std::abs(travelY);
                const float major = xMajor ? travelX : travelY;
                const float minorStep = (xMajor ? travelY : travelX) / std::abs(major);
                const int sign = major > 0.f ? 1 : -1;
                const float spacing = static_cast<float>(ESM::getCellSize(mWorldspace)) / sCellVertices;
                const float stepLength = spacing * std::sqrt(1.f + minorStep * minorStep);
                const float elevation = std::atan2(towardsSun.z(), horizontal);
                const float upperFall = stepLength * std::tan(std::max(0.f, elevation - sPenumbra));
                const float lowerFall = stepLength * std::tan(std::min(osg::PI_2f - 0.01f, elevation + sPenumbra));
                const auto index = [xMajor](int majorIndex, int minorIndex) {
                    return xMajor ? minorIndex * sSize + majorIndex : majorIndex * sSize + minorIndex;
                };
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
                        upper[i] = std::max(upper[i], upper[a] + (upper[b] - upper[a]) * weight - upperFall);
                        lower[i] = std::max(lower[i], lower[a] + (lower[b] - lower[a]) * weight - lowerFall);
                    }
                }
            }

            const auto [lowest, highestLand] = std::minmax_element(heights.begin(), heights.end());
            const float highest = std::max(*highestLand, *std::max_element(upper.begin(), upper.end()));
            mZRange = osg::Vec2f(*lowest, std::max(highest, *lowest + 1.f));
            const float scale = 65535.f / (mZRange.y() - mZRange.x());

            mImage = new osg::Image;
            mImage->allocateImage(sSize, sSize, 1, GL_RG, GL_UNSIGNED_SHORT);
            mImage->setInternalTextureFormat(GL_RG16);
            auto* data = reinterpret_cast<std::uint16_t*>(mImage->data());
            for (std::size_t i = 0; i < heights.size(); ++i)
            {
                data[2 * i] = static_cast<std::uint16_t>(std::lround((upper[i] - mZRange.x()) * scale));
                data[2 * i + 1] = static_cast<std::uint16_t>(std::lround((lower[i] - mZRange.x()) * scale));
            }
        }
    };

    TerrainHeightShadows::TerrainHeightShadows(SceneUtil::SharedUniformStateUpdater* uniforms, int textureUnit,
        SceneUtil::WorkQueue* workQueue, TerrainStorage* storage)
        : mUniforms(uniforms)
        , mWorkQueue(workQueue)
        , mStorage(storage)
    {
        mUniforms->enableHeightShadows(textureUnit);
    }

    TerrainHeightShadows::~TerrainHeightShadows()
    {
        if (mWork)
            mWork->waitTillDone();
    }

    void TerrainHeightShadows::update(
        const osg::Vec3f& playerPos, const osg::Vec3f& towardsSun, bool exterior, ESM::RefId worldspace)
    {
        if (mWork && mWork->isDone())
            applyResult();

        // Shown only around the grid's centre: after a long jump the old grid would shade the wrong land.
        bool current = false;
        if (exterior && !ESM::isEsm4Ext(worldspace))
        {
            const float spacing = static_cast<float>(ESM::getCellSize(worldspace)) / sCellVertices;
            const osg::Vec2i origin(static_cast<int>(std::floor(playerPos.x() / spacing)) - sSize / 2,
                static_cast<int>(std::floor(playerPos.y() / spacing)) - sSize / 2);
            current = mHeights && worldspace == mWorldspace && std::abs(origin.x() - mOrigin.x()) <= sRecentre
                && std::abs(origin.y() - mOrigin.y()) <= sRecentre;
            osg::Vec3f sun = towardsSun;
            sun.normalize();
            if (!mWork)
            {
                if (!current)
                    schedule(origin, worldspace, sun, true);
                else if (sResweep || sun * mTowardsSun < sTurnCos)
                    schedule(mOrigin, worldspace, sun, false);
            }
        }
        mUniforms->setHeightShadows(mTexture, mTransform, current ? mZRange : osg::Vec2f());
    }

    void TerrainHeightShadows::schedule(
        osg::Vec2i origin, ESM::RefId worldspace, const osg::Vec3f& towardsSun, bool newHeights)
    {
        mWork = std::make_shared<HeightShadowWork>(
            mStorage, worldspace, origin, newHeights ? nullptr : mHeights, towardsSun);
        mWorkQueue->addWorkItem(mWork);
    }

    void TerrainHeightShadows::applyResult()
    {
        const std::shared_ptr<HeightShadowWork> work = std::move(mWork);
        mHeights = work->mHeights;
        mOrigin = work->mOrigin;
        mWorldspace = work->mWorldspace;
        mTowardsSun = work->mTowardsSun;

        // A new texture each time: the stateset being drawn keeps the old one until its next update.
        osg::ref_ptr<osg::Texture2D> texture = new osg::Texture2D(work->mImage);
        texture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
        texture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        texture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        texture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        texture->setResizeNonPowerOfTwoHint(false);
        texture->setUnRefImageDataAfterApply(true);

        // world xy to uv: texel i is land vertex mOrigin + i
        const float spacing = static_cast<float>(ESM::getCellSize(mWorldspace)) / sCellVertices;
        const float scale = 1.f / (spacing * sSize);
        mTexture = texture;
        mTransform = osg::Vec4f(scale, scale, (0.5f - mOrigin.x()) / sSize, (0.5f - mOrigin.y()) / sSize);
        mZRange = work->mZRange;
    }
}
