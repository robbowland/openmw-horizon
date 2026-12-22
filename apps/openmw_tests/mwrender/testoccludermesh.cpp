#include <apps/openmw/mwrender/occlusionculling.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <osg/BlendFunc>
#include <osg/FrontFace>
#include <osg/Geometry>
#include <osg/Group>

#include <vector>

namespace MWRender
{
    namespace
    {
        using namespace testing;

        struct OccluderMeshTest : Test
        {
            // A triangle 100 units wide and one a tenth of that.
            const std::vector<osg::Vec3f> mVertices{ { 0, 0, 0 }, { 100, 0, 0 }, { 0, 100, 0 }, { 0, 0, 1 },
                { 10, 0, 1 }, { 0, 10, 1 } };
            osg::ref_ptr<osg::Geometry> mGeometry = new osg::Geometry;
            osg::ref_ptr<osg::Group> mObject = new osg::Group;

            OccluderMeshTest()
            {
                mGeometry->setVertexArray(new osg::Vec3Array(mVertices.begin(), mVertices.end()));
                mObject->addChild(mGeometry);
            }

            OccluderMesh build(std::initializer_list<GLushort> indices)
            {
                mGeometry->addPrimitiveSet(new osg::DrawElementsUShort(GL_TRIANGLES, indices.begin(), indices.end()));
                return buildOccluderMesh(mObject, 7, 1.f);
            }
        };

        TEST_F(OccluderMeshTest, shouldKeepLargeTrianglesAsTheyAre)
        {
            const OccluderMesh mesh = build({ 3, 4, 5, 0, 1, 2 });
            EXPECT_THAT(mesh.indices, ElementsAre(0, 1, 2));
            ASSERT_EQ(mesh.vertices.size(), 3);
            for (std::size_t i = 0; i < 3; ++i)
                EXPECT_LT((mesh.vertices[i] - mVertices[i]).length(), 0.01f);
        }

        TEST_F(OccluderMeshTest, shouldLeaveOutTrianglesWithoutVertices)
        {
            EXPECT_THAT(build({ 0, 1, 6 }).indices, IsEmpty());
        }

        TEST_F(OccluderMeshTest, shouldLeaveOutSeeThroughDrawables)
        {
            mObject->getOrCreateStateSet()->setAttributeAndModes(new osg::BlendFunc);
            EXPECT_THAT(build({ 0, 1, 2 }).indices, IsEmpty());
        }

        TEST_F(OccluderMeshTest, shouldLeaveOutDrawablesWithClockwiseFront)
        {
            mObject->getOrCreateStateSet()->setAttribute(new osg::FrontFace(osg::FrontFace::CLOCKWISE));
            EXPECT_THAT(build({ 0, 1, 2 }).indices, IsEmpty());
        }
    }
}
