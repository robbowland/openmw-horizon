#include <apps/openmw/mwrender/posturecontroller.hpp>

#include <osg/FrameStamp>
#include <osg/Group>
#include <osgUtil/UpdateVisitor>

#include <gtest/gtest.h>

namespace MWRender
{
    namespace
    {
        // A bone 10 above the model's origin, turned by a PostureController on the root
        struct PostureControllerTest : ::testing::Test
        {
            osg::ref_ptr<osg::Group> mModel = new osg::Group;
            osg::ref_ptr<osg::MatrixTransform> mBone = new osg::MatrixTransform(osg::Matrix::translate(0, 0, 10));
            std::shared_ptr<PostureState> mState = std::make_shared<PostureState>();
            osg::ref_ptr<osg::FrameStamp> mStamp = new osg::FrameStamp;
            osgUtil::UpdateVisitor mVisitor;

            PostureControllerTest()
            {
                mModel->addChild(mBone);
                mState->mBones["head"];
                mModel->setUpdateCallback(new PostureController(mModel, mState, { { "head", mBone } }));
                mVisitor.setFrameStamp(mStamp);
            }

            void setTurn(const std::optional<osg::Vec3f>& degrees, float seconds, std::string_view layer)
            {
                mState->setTurn("Head", degrees, seconds, layer);
            }

            // Where the bone's forward (+y) points after `seconds` more
            osg::Vec3f forwardAfter(double seconds)
            {
                mStamp->setSimulationTime(mStamp->getSimulationTime() + seconds);
                mModel->accept(mVisitor);
                EXPECT_FLOAT_EQ(mBone->getMatrix().getTrans().z(), 10.f);
                return osg::Matrix::transform3x3(osg::Vec3f(0, 1, 0), mBone->getMatrix());
            }
        };

        void expectNear(const osg::Vec3f& actual, const osg::Vec3f& expected)
        {
            EXPECT_NEAR((actual - expected).length(), 0.f, 1e-3f) << actual.x() << " " << actual.y() << " " << actual.z();
        }

        TEST_F(PostureControllerTest, positivePitchShouldTurnForwardUp)
        {
            setTurn(osg::Vec3f(90, 0, 0), 0, "");
            expectNear(forwardAfter(0.1), osg::Vec3f(0, 0, 1));
        }

        TEST_F(PostureControllerTest, layersShouldAddUpInNameOrderWhicheverWasSetLast)
        {
            // yaw first, then pitch: forward goes to the left and stays there
            setTurn(osg::Vec3f(90, 0, 0), 0, "b");
            setTurn(osg::Vec3f(0, 0, 90), 0, "a");
            expectNear(forwardAfter(0.1), osg::Vec3f(-1, 0, 0));
            setTurn(osg::Vec3f(0, 0, 90), 0, "a");
            expectNear(forwardAfter(0.1), osg::Vec3f(-1, 0, 0));
        }

        TEST_F(PostureControllerTest, clearingALayerShouldLeaveTheOthersAndForgetIt)
        {
            setTurn(osg::Vec3f(0, 0, 90), 0, "");
            setTurn(osg::Vec3f(0, 0, 90), 0, "gesture");
            expectNear(forwardAfter(0.1), osg::Vec3f(0, -1, 0));
            setTurn(std::nullopt, 0.1f, "gesture");
            for (int i = 0; i < 20; ++i)
                forwardAfter(0.1);
            expectNear(forwardAfter(0.1), osg::Vec3f(-1, 0, 0));
            EXPECT_EQ(mState->mBones["head"].size(), 1);
        }

        TEST_F(PostureControllerTest, aBoneNoClipPosesShouldReturnToItsOwnPose)
        {
            setTurn(osg::Vec3f(0, 0, 90), 0, "gesture");
            forwardAfter(0.1);
            forwardAfter(0.1);
            setTurn(std::nullopt, 0, "gesture");
            expectNear(forwardAfter(0.1), osg::Vec3f(0, 1, 0));
            EXPECT_TRUE(mState->mBones["head"].empty());
        }
    }
}
