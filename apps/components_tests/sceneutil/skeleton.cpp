#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/riggeometry.hpp>
#include <components/sceneutil/skeleton.hpp>

#include <osg/Geometry>
#include <osg/MatrixTransform>
#include <osgUtil/UpdateVisitor>

#include <gtest/gtest.h>

namespace SceneUtil
{
    namespace
    {
        /// Poses a bone after the bones and skins below it, as the layers over an animation do.
        struct PoseAfterwards : NodeCallback<PoseAfterwards, osg::MatrixTransform*>
        {
            osg::Vec3f mPlace;

            void operator()(osg::MatrixTransform* node, osg::NodeVisitor* nv)
            {
                node->setMatrix(osg::Matrix::identity());
                traverse(node, nv);
                node->setMatrix(osg::Matrix::translate(mPlace));
            }
        };

        TEST(SceneUtilSkeletonTest, skinUnderABoneShouldFollowAPoseWrittenAfterIt)
        {
            osg::ref_ptr<osg::Vec3Array> vertices = new osg::Vec3Array;
            vertices->push_back(osg::Vec3f());
            osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry;
            geometry->setVertexArray(vertices);

            osg::ref_ptr<RigGeometry> rig = new RigGeometry;
            rig->setSourceGeometry(geometry);
            rig->setBoneInfo({ { "bone", osg::BoundingSpheref(osg::Vec3f(), 1.f), osg::Matrixf::identity() } });
            rig->setInfluences({ { { 0, 1.f } } });

            osg::ref_ptr<osg::MatrixTransform> bone = new osg::MatrixTransform;
            bone->setName("bone");
            bone->addChild(rig);
            osg::ref_ptr<PoseAfterwards> pose = new PoseAfterwards;
            bone->addUpdateCallback(pose);
            osg::ref_ptr<Skeleton> skeleton = new Skeleton;
            skeleton->addChild(bone);

            osgUtil::UpdateVisitor visitor;
            for (unsigned int frame = 1; frame <= 2; ++frame)
            {
                pose->mPlace = osg::Vec3f(100.f * frame, 0.f, 0.f);
                visitor.setTraversalNumber(frame);
                skeleton->accept(visitor);
                EXPECT_NEAR(skeleton->getBound().center().x(), pose->mPlace.x(), 1e-3f) << "frame " << frame;
            }
        }
    }
}
