#include <components/sceneutil/occlusionculling.hpp>

#include <gtest/gtest.h>

namespace
{
    using namespace testing;

    struct OcclusionCullerTest : Test
    {
        // A wall 10 units in front of a camera that looks along -Z, wound to face it.
        const std::vector<osg::Vec3f> mWall{ { -4, -4, -10 }, { 4, -4, -10 }, { 4, 4, -10 }, { -4, 4, -10 } };
        const osg::BoundingBox mWallBounds{ -4, -4, -10, 4, 4, -10 };
        const std::vector<unsigned int> mFacingCamera{ 0, 1, 2, 0, 2, 3 };
        const std::vector<unsigned int> mFacingAway{ 0, 2, 1, 0, 3, 2 };
        const osg::BoundingBox mBoxBehindWall{ -1, -1, -21, 1, 1, -19 };
        osg::ref_ptr<SceneUtil::OcclusionCuller> mCuller = new SceneUtil::OcclusionCuller(512, 256);

        void beginFrame(const osg::Matrixd& view = {})
        {
            mCuller->beginFrame(view, osg::Matrixd::perspective(60, 1, 0.1, 1000));
        }
    };

    TEST_F(OcclusionCullerTest, wallShouldHideWhatIsBehindItOnly)
    {
        beginFrame();
        mCuller->rasterizeOccluder(mWallBounds, mWall, mFacingCamera);
        EXPECT_FALSE(mCuller->testVisibleAABB(mBoxBehindWall));
        EXPECT_TRUE(mCuller->testVisibleAABB(osg::BoundingBox(-1, -1, -9, 1, 1, -7)));
        EXPECT_TRUE(mCuller->testVisibleAABB(osg::BoundingBox(6, -1, -21, 18, 1, -19)));
    }

    TEST_F(OcclusionCullerTest, backOfWallShouldHideNothing)
    {
        beginFrame();
        mCuller->rasterizeOccluder(mWallBounds, mWall, mFacingAway);
        EXPECT_TRUE(mCuller->testVisibleAABB(mBoxBehindWall));
    }

    TEST_F(OcclusionCullerTest, occluderThatCannotShowShouldNotBeDrawn)
    {
        beginFrame(osg::Matrixd::rotate(osg::PI, osg::Vec3d(0, 1, 0)));
        mCuller->rasterizeOccluder(mWallBounds, mWall, mFacingCamera);
        EXPECT_EQ(mCuller->getNumBuildingOccluders(), 0);
    }
}
