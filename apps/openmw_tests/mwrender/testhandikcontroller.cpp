#include <apps/openmw/mwrender/handikcontroller.hpp>

#include <osg/FrameStamp>
#include <osg/Group>
#include <osgUtil/UpdateVisitor>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

namespace MWRender
{
    namespace
    {
        // A right arm hanging from a model's shoulder, with a HandIkController on the root
        struct HandIkControllerTest : ::testing::Test
        {
            osg::ref_ptr<osg::Group> mModel = new osg::Group;
            osg::ref_ptr<osg::MatrixTransform> mHand
                = new osg::MatrixTransform(osg::Matrix::rotate(osg::PI_2, 1, 0, 0) * osg::Matrix::translate(17, 0, 0));
            osg::ref_ptr<osg::MatrixTransform> mUpperArm = new osg::MatrixTransform;
            std::shared_ptr<HandIkState> mState = std::make_shared<HandIkState>();
            std::shared_ptr<HandIkBones> mBones = std::make_shared<HandIkBones>();
            osg::ref_ptr<osg::FrameStamp> mStamp = new osg::FrameStamp;
            osgUtil::UpdateVisitor mVisitor;

            HandIkControllerTest()
            {
                osg::Matrix shoulder(HandIk::axes(osg::Vec3f(0, 0, -1), osg::Vec3f(-1, 0, 0)));
                shoulder.setTrans(11, 0, 110);
                mUpperArm->setMatrix(shoulder);
                osg::ref_ptr<osg::MatrixTransform> forearm = new osg::MatrixTransform(
                    osg::Matrix::rotate(osg::DegreesToRadians(-15.), 0, 0, 1) * osg::Matrix::translate(18, 0, 0));
                mModel->addChild(mUpperArm);
                mUpperArm->addChild(forearm);
                forearm->addChild(mHand);
                std::array<HandIkController::Arm, 2> arms;
                arms[1].mUpperArm = mUpperArm;
                arms[1].mForearm = forearm;
                arms[1].mHand = mHand;
                mModel->setUpdateCallback(
                    new HandIkController(mModel, nullptr, mState, mBones, std::move(arms), "test"));
                mVisitor.setFrameStamp(mStamp);
            }

            HandIkState::Hand& hand() { return mState->mHands[1]; }

            void setTarget(const osg::Vec3f& position)
            {
                hand().mTarget.emplace();
                hand().mTarget->mPosition = position;
                hand().mReleased = false;
            }

            void pass(double seconds) { mStamp->setSimulationTime(mStamp->getSimulationTime() + seconds); }

            void update(int frames)
            {
                for (int i = 0; i < frames; ++i)
                {
                    pass(1 / 60.);
                    mModel->accept(mVisitor);
                }
            }

            osg::Vec3f wrist() const { return osg::computeLocalToWorld(mHand->getParentalNodePaths()[0]).getTrans(); }

            /// The place that the palm touches.
            osg::Vec3f palm() const
            {
                return osg::Vec3f(4, 1.2f, 0) * osg::computeLocalToWorld(mHand->getParentalNodePaths()[0]);
            }
        };

        TEST_F(HandIkControllerTest, handShouldReachItsTargetAndGiveTheArmBack)
        {
            update(1);
            const osg::Vec3f hanging = wrist();
            setTarget(osg::Vec3f(11, 28, 105));
            update(40);
            EXPECT_LT((palm() - osg::Vec3f(11, 28, 105)).length(), 0.2f);
            hand().mReleased = true;
            update(60);
            EXPECT_LT((wrist() - hanging).length(), 0.01f);
            EXPECT_FALSE(hand().mTarget);
        }

        TEST_F(HandIkControllerTest, handShouldSetOutAsGentlyAfterARestAsTheFirstTime)
        {
            setTarget(osg::Vec3f(11, 28, 105));
            update(6);
            const osg::Vec3f first = wrist();
            hand().mReleased = true;
            update(60);
            pass(5); // without an update: the controller is only there while a hand has a target
            setTarget(osg::Vec3f(11, 28, 105));
            update(6);
            EXPECT_LT((wrist() - first).length(), 0.01f);
        }

        TEST_F(HandIkControllerTest, handSlidingOnAWallShouldKeepItsHeightWhileTheShoulderBobs)
        {
            setTarget(osg::Vec3f(11, 28, 105));
            hand().mTarget->mNormal = osg::Vec3f(0, -1, 0);
            hand().mTarget->mFollow = osg::Vec3f(0, 24, -5);
            update(60);
            float lowest = palm().z(), highest = lowest;
            for (int i = 0; i < 120; ++i)
            {
                mBones->restore();
                osg::Matrix shoulder = mUpperArm->getMatrix();
                shoulder.setTrans(11, 0, 110 + 4 * std::sin(i / 60.f * 7)); // about one step a second
                mUpperArm->setMatrix(shoulder);
                update(1);
                lowest = std::min(lowest, palm().z());
                highest = std::max(highest, palm().z());
            }
            EXPECT_LT(highest - lowest, 2.5f); // of the shoulder's 8
        }
    }
}
