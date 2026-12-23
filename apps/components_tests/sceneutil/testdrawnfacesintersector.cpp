#include <components/sceneutil/drawnfacesintersector.hpp>

#include <osg/FrontFace>
#include <osg/Geometry>
#include <osg/MatrixTransform>
#include <osgUtil/IntersectionVisitor>

#include <gtest/gtest.h>

namespace
{
    using namespace testing;
    using namespace SceneUtil;

    const osg::Vec3f sTowardStart(0, -1, 0);

    /// A square across the y axis, its front looking to -y unless `turned`.
    osg::ref_ptr<osg::Geometry> makeWall(float y, bool turned = false)
    {
        osg::ref_ptr<osg::Vec3Array> vertices(new osg::Vec3Array);
        for (const auto& [x, z] : { std::pair(-1.f, -1.f), std::pair(1.f, -1.f), std::pair(1.f, 1.f), std::pair(-1.f, 1.f) })
            vertices->push_back(osg::Vec3f(turned ? -x : x, y, z));
        osg::ref_ptr<osg::Geometry> wall(new osg::Geometry);
        wall->setVertexArray(vertices);
        wall->addPrimitiveSet(new osg::DrawArrays(osg::PrimitiveSet::TRIANGLE_FAN, 0, 4));
        return wall;
    }

    struct DrawnFacesIntersectorTest : Test
    {
        osg::ref_ptr<osg::Group> mScene = new osg::Group;
        osg::ref_ptr<osgUtil::LineSegmentIntersector> mLine
            = new DrawnFacesIntersector(osgUtil::Intersector::MODEL, osg::Vec3d(0.2, 0, 0.1), osg::Vec3d(0.2, 100, 0.1));

        DrawnFacesIntersectorTest()
        {
            mScene->getOrCreateStateSet()->setMode(GL_CULL_FACE, osg::StateAttribute::ON);
            mLine->setIntersectionLimit(osgUtil::Intersector::LIMIT_NEAREST);
        }

        osgUtil::LineSegmentIntersector::Intersection meet()
        {
            osgUtil::IntersectionVisitor visitor(mLine);
            mScene->accept(visitor);
            return mLine->getFirstIntersection();
        }
    };

    TEST_F(DrawnFacesIntersectorTest, passesThroughAWallSeenFromBehind)
    {
        mScene->addChild(makeWall(10, true));
        mScene->addChild(makeWall(20));
        const auto hit = meet();
        EXPECT_FLOAT_EQ(hit.getWorldIntersectPoint().y(), 20);
        EXPECT_EQ(hit.getWorldIntersectNormal(), sTowardStart);
    }

    TEST_F(DrawnFacesIntersectorTest, meetsNothingWhereNothingIsDrawn)
    {
        mScene->addChild(makeWall(10, true));
        meet();
        EXPECT_FALSE(mLine->containsIntersections());
    }

    TEST_F(DrawnFacesIntersectorTest, meetsATwoSidedWallOnTheSideItComesFrom)
    {
        const osg::ref_ptr<osg::Geometry> cloth = makeWall(10, true);
        cloth->getOrCreateStateSet()->setMode(GL_CULL_FACE, osg::StateAttribute::OFF);
        mScene->addChild(cloth);
        mScene->addChild(makeWall(20));
        const auto hit = meet();
        EXPECT_FLOAT_EQ(hit.getWorldIntersectPoint().y(), 10);
        EXPECT_EQ(hit.getWorldIntersectNormal(), sTowardStart);
    }

    TEST_F(DrawnFacesIntersectorTest, followsAnOverridingParent)
    {
        mScene->getStateSet()->setMode(GL_CULL_FACE, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
        const osg::ref_ptr<osg::Geometry> cloth = makeWall(10, true);
        cloth->getOrCreateStateSet()->setMode(GL_CULL_FACE, osg::StateAttribute::OFF);
        mScene->addChild(cloth);
        meet();
        EXPECT_FALSE(mLine->containsIntersections());
    }

    TEST_F(DrawnFacesIntersectorTest, meetsAMirroredPartWhoseWindingIsTurnedBack)
    {
        const osg::ref_ptr<osg::MatrixTransform> left(new osg::MatrixTransform(osg::Matrix::scale(-1, 1, 1)));
        left->addChild(makeWall(10));
        mScene->addChild(left);
        meet();
        EXPECT_FALSE(mLine->containsIntersections());

        left->getOrCreateStateSet()->setAttribute(new osg::FrontFace(osg::FrontFace::CLOCKWISE));
        const auto hit = meet();
        ASSERT_TRUE(mLine->containsIntersections());
        EXPECT_FLOAT_EQ(hit.getWorldIntersectPoint().y(), 10);
        EXPECT_EQ(hit.getWorldIntersectNormal(), sTowardStart);
    }

    TEST_F(DrawnFacesIntersectorTest, meetsWhatStandsUnderATransform)
    {
        const osg::ref_ptr<osg::MatrixTransform> house(new osg::MatrixTransform(osg::Matrix::translate(0, 30, 0)));
        house->addChild(makeWall(10, true));
        house->addChild(makeWall(20));
        mScene->addChild(house);
        EXPECT_FLOAT_EQ(meet().getWorldIntersectPoint().y(), 50);
    }
}
