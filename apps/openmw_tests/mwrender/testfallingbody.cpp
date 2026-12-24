#include "apps/openmw/mwrender/fallingbody.hpp"

#include <optional>
#include <utility>
#include <vector>

#include <osg/FrameStamp>
#include <osg/MatrixTransform>
#include <osg/NodeVisitor>

#include <gtest/gtest.h>

namespace
{
    using namespace MWRender;

    /// An actor, what leans it, its model, and a bone whose parent the clip still moves.
    struct Actor
    {
        osg::ref_ptr<osg::MatrixTransform> mActor = new osg::MatrixTransform(osg::Matrix::translate(500, 700, 90));
        osg::ref_ptr<osg::MatrixTransform> mLean = new osg::MatrixTransform;
        osg::ref_ptr<osg::Group> mModel = new osg::Group;
        osg::ref_ptr<osg::MatrixTransform> mRoot = new osg::MatrixTransform(osg::Matrix::translate(0, 0, 60));
        osg::ref_ptr<osg::MatrixTransform> mPelvis = new osg::MatrixTransform;
        osg::ref_ptr<osg::MatrixTransform> mSpine = new osg::MatrixTransform(osg::Matrix::translate(12, 0, 0));
        std::vector<BodyJoint> mJoints;
        double mTime = 0;

        Actor()
        {
            mActor->addChild(mLean);
            mLean->addChild(mModel);
            mModel->addChild(mRoot);
            mRoot->addChild(mPelvis);
            mPelvis->addChild(mSpine);
            mPelvis->setName("Bip01 Pelvis");
            mSpine->setName("Bip01 Spine");
            for (const auto& [bone, parent] : { std::pair{ mPelvis, std::optional<std::size_t>() },
                     std::pair{ mSpine, std::optional<std::size_t>(0) } })
            {
                BodyJoint joint;
                joint.mNode = bone;
                joint.mName = bone->getName();
                joint.mParent = parent;
                joint.mPosition = getPlace(*bone);
                joint.mGirth = 8.f;
                mJoints.push_back(joint);
            }
        }

        static osg::Vec3f getPlace(const osg::Node& node)
        {
            return osg::computeLocalToWorld(node.getParentalNodePaths()[0]).getTrans();
        }

        osg::ref_ptr<FallingBody> drop(const BodyDrop& how) const
        {
            const auto level = [](const osg::Vec3f& from, const osg::Vec3f& to) -> std::optional<LimpBody::Ground> {
                if (from.z() < 0.f || to.z() >= 0.f)
                    return std::nullopt;
                return LimpBody::Ground{ from + (to - from) * (from.z() / (from.z() - to.z())), { 0, 0, 1 } };
            };
            osg::ref_ptr<FallingBody> body = new FallingBody(mActor, mModel, mJoints, level, how);
            mRoot->setUpdateCallback(body);
            return body;
        }

        void live(float seconds)
        {
            osg::NodeVisitor visitor(osg::NodeVisitor::UPDATE_VISITOR, osg::NodeVisitor::TRAVERSE_ALL_CHILDREN);
            osg::ref_ptr<osg::FrameStamp> stamp = new osg::FrameStamp;
            visitor.setFrameStamp(stamp);
            for (const double end = mTime + seconds; mTime < end; mTime += 1. / 60)
            {
                stamp->setSimulationTime(mTime);
                mActor->accept(visitor);
            }
        }
    };

    TEST(MWRenderFallingBodyTest, liesWhereItFellWhateverMovesAboveIt)
    {
        Actor slain;
        const osg::ref_ptr<FallingBody> body = slain.drop({});
        slain.live(0.2f);
        EXPECT_TRUE(body->getRestingPose().empty()) << "while it falls";
        slain.live(7.f);
        const BodyPose pose = body->getRestingPose();
        ASSERT_EQ(pose.size(), 2u);
        const osg::Vec3f spine = Actor::getPlace(*slain.mSpine);
        EXPECT_LT(spine.z(), 40.f);

        slain.mRoot->setMatrix(osg::Matrix::translate(30, -20, 10)); // its death goes on
        slain.live(0.1f);
        EXPECT_LT((Actor::getPlace(*slain.mSpine) - spine).length(), 0.01f);

        Actor found;
        found.mLean->setMatrix(osg::Matrix::rotate(0.4, 1, 0, 0));
        found.mRoot->setMatrix(osg::Matrix::translate(-8, 5, 3));
        BodyDrop drop;
        drop.mPose = pose;
        found.drop(drop);
        found.live(0.1f);
        EXPECT_LT((Actor::getPlace(*found.mSpine) - spine).length(), 0.01f);
    }
}
