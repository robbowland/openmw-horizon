#include <benchmark/benchmark.h>

#include <components/detournavigator/agentbounds.hpp>
#include <components/detournavigator/makenavmesh.hpp>
#include <components/detournavigator/preparednavmeshdata.hpp>
#include <components/detournavigator/recastglobalallocator.hpp>
#include <components/detournavigator/recastmeshbuilder.hpp>
#include <components/detournavigator/settings.hpp>
#include <components/detournavigator/settingsutils.hpp>
#include <components/esm3/loadland.hpp>
#include <components/misc/constants.hpp>

#include <BulletCollision/CollisionShapes/btBoxShape.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>
#include <utility>
#include <vector>

namespace
{
    using namespace DetourNavigator;

    // The [Navigator] defaults (files/settings-default.cfg), Morrowind's fSwimHeightScale and the
    // fFallDamageDistanceMin of the pack this was written for.
    RecastSettings makeRecastSettings(bool dropLinks)
    {
        RecastSettings result;
        result.mCellHeight = 0.2f;
        result.mCellSize = 0.2f;
        result.mDetailSampleDist = 6;
        result.mDetailSampleMaxError = 1;
        result.mMaxClimb = Constants::sStepSizeUp;
        result.mMaxSimplificationError = 1.3f;
        result.mMaxSlope = Constants::sMaxSlope;
        result.mRecastScaleFactor = 0.029411764705882353f;
        result.mSwimHeightScale = 0.9f;
        result.mBorderSize = 16;
        result.mMaxEdgeLen = 12;
        result.mMaxVertsPerPoly = 6;
        result.mRegionMergeArea = 400;
        result.mRegionMinArea = 64;
        result.mTileSize = 128;
        if (dropLinks)
            result.mDropLinks = DropLinkSettings{ .mFallDamageDistanceMin = 300 };
        return result;
    }

    // One exterior cell of rolling hills with a town on its middle 4 by 4 tiles: 160 boxes for houses, walls, rocks
    // and crates, 40 to 500 units high, turned every way.
    struct Cell
    {
        std::vector<float> mHeights;
        float mMinHeight = 0;
        float mMaxHeight = 0;
        std::vector<std::pair<std::unique_ptr<btBoxShape>, btTransform>> mBoxes;
    };

    constexpr int landSize = ESM::Land::LAND_SIZE;
    constexpr int cellSize = Constants::CellSizeInUnits;
    constexpr float landStep = static_cast<float>(cellSize) / (landSize - 1);

    Cell makeCell()
    {
        Cell result;
        for (int y = 0; y < landSize; ++y)
            for (int x = 0; x < landSize; ++x)
                result.mHeights.push_back(
                    400 * std::sin(x * 0.07f) * std::cos(y * 0.05f) + 150 * std::sin(x * 0.23f + y * 0.11f));
        result.mMinHeight = *std::min_element(result.mHeights.begin(), result.mHeights.end());
        result.mMaxHeight = *std::max_element(result.mHeights.begin(), result.mHeights.end());

        const auto getGround = [&](float x, float y) {
            return result.mHeights[static_cast<int>(std::round(x / landStep))
                + static_cast<int>(std::round(y / landStep)) * landSize];
        };
        std::minstd_rand random(20261204);
        std::uniform_real_distribution<float> position(2700, 6000);
        std::uniform_real_distribution<float> halfWidth(50, 350);
        std::uniform_real_distribution<float> height(40, 500);
        std::uniform_real_distribution<float> yaw(0, osg::PIf);
        for (int i = 0; i < 160; ++i)
        {
            const float x = position(random);
            const float y = position(random);
            const float top = height(random);
            constexpr float sunk = 50;
            const float halfHeight = (top + sunk) / 2;
            const float halfX = halfWidth(random);
            const float halfY = halfWidth(random);
            result.mBoxes.emplace_back(std::make_unique<btBoxShape>(btVector3(halfX, halfY, halfHeight)),
                btTransform(btQuaternion(btVector3(0, 0, 1), yaw(random)),
                    btVector3(x, y, getGround(x, y) - sunk + halfHeight)));
        }
        return result;
    }

    std::vector<std::pair<TilePosition, std::shared_ptr<RecastMesh>>> makeTileMeshes(
        const Cell& cell, const RecastSettings& settings)
    {
        std::vector<std::pair<TilePosition, std::shared_ptr<RecastMesh>>> result;
        for (int x = 3; x <= 6; ++x)
            for (int y = 3; y <= 6; ++y)
            {
                const TilePosition position(x, y);
                RecastMeshBuilder builder(makeRealTileBoundsWithBorder(settings, position));
                builder.addHeightfield(
                    osg::Vec2i(0, 0), cellSize, cell.mHeights.data(), landSize, cell.mMinHeight, cell.mMaxHeight);
                for (const auto& [box, transform] : cell.mBoxes)
                    builder.addObject(*box, transform, AreaType_ground);
                result.emplace_back(position, std::move(builder).create(Version{ 0, 0 }));
            }
        return result;
    }

    void prepareNavMeshTileData(benchmark::State& state)
    {
        const RecastSettings settings = makeRecastSettings(state.range(0) != 0);
        const Cell cell = makeCell();
        const auto tiles = makeTileMeshes(cell, settings);
        const AgentBounds agentBounds{ CollisionShapeType::Aabb, { 29.27999496459961f, 28.479997634887695f, 66.5f } };
        const ESM::RefId worldspace = ESM::RefId::stringRefId("sys::default");
        std::size_t links = 0;
        std::size_t polygons = 0;

        for (auto _ : state)
        {
            links = 0;
            polygons = 0;
            for (const auto& [position, mesh] : tiles)
            {
                const std::unique_ptr<PreparedNavMeshData> data
                    = DetourNavigator::prepareNavMeshTileData(*mesh, worldspace, position, agentBounds, settings);
                if (data == nullptr)
                    continue;
                links += data->mOffMeshConnections.size();
                polygons += static_cast<std::size_t>(data->mPolyMesh.npolys);
                benchmark::DoNotOptimize(data.get());
            }
        }

        state.counters["tiles"] = static_cast<double>(tiles.size());
        state.counters["links"] = static_cast<double>(links);
        state.counters["polygons"] = static_cast<double>(polygons);
    }

    BENCHMARK(prepareNavMeshTileData)->ArgName("dropLinks")->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond);
}

int main(int argc, char** argv)
{
    // As the game and navmeshtool do before building tiles.
    DetourNavigator::RecastGlobalAllocator::init();
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv))
        return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
