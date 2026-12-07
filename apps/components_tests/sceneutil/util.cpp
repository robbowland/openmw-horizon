#include <components/sceneutil/util.hpp>

#include <osg/Matrixd>
#include <osg/Polytope>

#include <gtest/gtest.h>

namespace
{
    using namespace SceneUtil;

    osg::Polytope makeFrustum(const osg::Vec3d& eye, const osg::Vec3d& center)
    {
        osg::Polytope frustum;
        frustum.setToUnitFrustum();
        const osg::Matrixd view = osg::Matrixd::lookAt(eye, center, osg::Vec3d(0, 0, 1));
        const osg::Matrixd projection = osg::Matrixd::perspective(60, 1, 1, 10000);
        frustum.transformProvidingInverse(view * projection);
        return frustum;
    }

    TEST(SceneUtilIsHorizontalRectangleInFrustum, should_accept_rectangle_in_front_of_camera)
    {
        const osg::Polytope frustum = makeFrustum(osg::Vec3d(0, 0, 100), osg::Vec3d(0, 1000, 0));
        EXPECT_TRUE(isHorizontalRectangleInFrustum(frustum, osg::Vec2f(-100, 500), osg::Vec2f(100, 1500), 0));
    }

    TEST(SceneUtilIsHorizontalRectangleInFrustum, should_reject_rectangle_behind_camera)
    {
        const osg::Polytope frustum = makeFrustum(osg::Vec3d(0, 0, 100), osg::Vec3d(0, 1000, 0));
        EXPECT_FALSE(isHorizontalRectangleInFrustum(frustum, osg::Vec2f(-100, -1500), osg::Vec2f(100, -500), 0));
    }

    TEST(SceneUtilIsHorizontalRectangleInFrustum, should_reject_plane_above_camera_looking_down)
    {
        const osg::Polytope frustum = makeFrustum(osg::Vec3d(0, 0, 100), osg::Vec3d(0, 1000, 0));
        EXPECT_FALSE(isHorizontalRectangleInFrustum(frustum, osg::Vec2f(-100, 500), osg::Vec2f(100, 600), 1000));
    }

    TEST(SceneUtilIsHorizontalRectangleInFrustum, should_reject_large_rectangle_straddling_two_planes_outside_frustum)
    {
        osg::Polytope frustum = makeFrustum(osg::Vec3d(0, 0, 100), osg::Vec3d(0, 1000, 100));
        const osg::Vec2f min(-50000, -50000);
        const osg::Vec2f max(50000, 50000);
        const float height = -20000;
        const osg::BoundingBox box(min.x(), min.y(), height, max.x(), max.y(), height);
        EXPECT_TRUE(frustum.contains(box));
        EXPECT_FALSE(isHorizontalRectangleInFrustum(frustum, min, max, height));
    }
}
