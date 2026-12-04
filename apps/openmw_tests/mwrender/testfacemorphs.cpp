#include <apps/openmw/mwrender/facemorphs.hpp>

#include <components/nif/controller.hpp>
#include <components/nif/data.hpp>
#include <components/nifosg/controller.hpp>
#include <components/sceneutil/morphgeometry.hpp>
#include <components/sceneutil/textkeymap.hpp>

#include <gtest/gtest.h>

#include <osg/Group>

#include <cmath>

namespace MWRender
{
    namespace
    {
        struct FixedSource : SceneUtil::ControllerSource
        {
            float mValue = 0.f;
            float getValue(osg::NodeVisitor*) override { return mValue; }
        };

        std::shared_ptr<Nif::FloatKeyMap> morphKeys(const std::vector<std::pair<float, float>>& keys)
        {
            auto map = std::make_shared<Nif::FloatKeyMap>();
            for (const auto& [time, value] : keys)
                map->mKeys.push_back({ time, { value, 0.f, 0.f } });
            return map;
        }

        // A head with the vanilla text keys (talk 0-1.333, blink 1.4-2) listing its eyelids before its mouth, as 203
        // of the pack's head meshes do (748 list the mouth first)
        struct FaceMorphsTest : testing::Test
        {
            Nif::NiMorphData mData;
            Nif::NiGeomMorpherController mNif;
            osg::ref_ptr<NifOsg::GeomMorpherController> mController;
            osg::ref_ptr<SceneUtil::MorphGeometry> mGeometry = new SceneUtil::MorphGeometry;
            osg::ref_ptr<osg::Group> mHead = new osg::Group;
            std::shared_ptr<FixedSource> mTime = std::make_shared<FixedSource>();
            float mTalkStop = 1.333f;
            osg::NodeVisitor mVisitor;
            FaceMorphs mFace;

            static constexpr unsigned sEyelids = 1;
            static constexpr unsigned sMouth = 2;

            FaceMorphsTest()
            {
                mData.mMorphs.resize(3);
                mData.mMorphs[0].mKeyFrames = morphKeys({ { 0.f, 0.f } });
                mData.mMorphs[sEyelids].mKeyFrames = morphKeys({ { 1.4f, 0.f }, { 1.7f, 1.f }, { 2.f, 0.f } });
                mData.mMorphs[sMouth].mKeyFrames = morphKeys({ { 0.f, 0.f }, { 1.333f, 1.f }, { 1.4f, 0.f } });
            }

            // loads the head as NpcAnimation does: its morph controller on its geometry, then the face bound to it
            void loadHead()
            {
                mNif.mData = Nif::NiMorphDataPtr(&mData);
                mController = new NifOsg::GeomMorpherController(&mNif);
                mController->setSource(mTime);
                for (std::size_t i = 0; i < mData.mMorphs.size(); ++i)
                    mGeometry->addMorphTarget(new osg::Vec3Array(1), 0.f);
                mGeometry->setUpdateCallback(mController);
                mHead->addChild(mGeometry);
                SceneUtil::TextKeyMap keys;
                keys.emplace(0.f, "talk: start");
                keys.emplace(mTalkStop, "talk: stop");
                keys.emplace(1.4f, "blink: start");
                keys.emplace(2.f, "blink: stop");
                mFace.bind(*mHead, keys);
            }

            // a target's weight with the head's own clock at `time`
            float weightAt(float time, unsigned target)
            {
                mTime->mValue = time;
                (*mController)(mGeometry.get(), &mVisitor);
                return mGeometry->getMorphTarget(target).getWeight();
            }
        };

        TEST_F(FaceMorphsTest, rolesComeFromTheKeysNotTheTargetOrder)
        {
            loadHead();
            mFace.set("Blink", 0.45f, 0.f);
            mFace.update(0.016f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sEyelids), 0.45f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sMouth), 0.f);
        }

        TEST_F(FaceMorphsTest, theHeadStillBlinksAndTalksUnderAnExpression)
        {
            loadHead();
            mFace.set("blink", 0.45f, 0.f);
            mFace.set("talk", 0.35f, 0.f);
            mFace.update(0.016f);
            EXPECT_NEAR(weightAt(1.55f, sEyelids), 0.95f, 1e-5f); // half way into a blink, plus 0.45
            EXPECT_FLOAT_EQ(weightAt(1.7f, sEyelids), 1.f); // shut, clamped
            EXPECT_NEAR(weightAt(0.6665f, sMouth), 0.85f, 1e-5f); // half open by speech, plus 0.35
        }

        TEST_F(FaceMorphsTest, easesTowardTheWeightOverAboutTheSeconds)
        {
            loadHead();
            mFace.set("talk", 1.f, 0.3f);
            mFace.update(0.1f);
            EXPECT_NEAR(weightAt(0.f, sMouth), 1.f - std::exp(-1.f), 1e-5f);
            mFace.update(0.2f);
            EXPECT_NEAR(weightAt(0.f, sMouth), 1.f - std::exp(-3.f), 1e-5f); // 95% at `seconds`
            mFace.update(1.f);
            EXPECT_EQ(weightAt(0.f, sMouth), 1.f); // settled exactly
            mFace.set("talk", 0.f, 0.f);
            mFace.update(0.016f);
            EXPECT_EQ(weightAt(0.f, sMouth), 0.f); // 0 seconds: at once
        }

        TEST_F(FaceMorphsTest, aWeightSetBeforeTheHeadLoadsReachesIt)
        {
            mFace.set("blink", 0.5f, 0.f);
            mFace.update(0.016f);
            loadHead();
            EXPECT_FLOAT_EQ(weightAt(2.f, sEyelids), 0.5f);
        }

        TEST_F(FaceMorphsTest, aRoleTheHeadLacksChangesNothingElse)
        {
            loadHead();
            mFace.set("anger", 1.f, 0.f); // a new role after the head is bound
            mFace.set("blink", 0.3f, 0.f);
            mFace.update(0.016f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sEyelids), 0.3f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sMouth), 0.f);
        }

        // Tamriel Data's Dagi heads: `talk: stop` at 1.267, before the mouth's top key at 1.333
        TEST_F(FaceMorphsTest, aMouthPeakingPastTalkStopIsStillTheMouth)
        {
            mTalkStop = 1.2667f;
            loadHead();
            mFace.set("talk", 0.35f, 0.f);
            mFace.update(0.016f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sMouth), 0.35f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sEyelids), 0.f);
        }

        // Westly's Faces Refurbished's tr_b_mao_m_head_v: the eyelids keyed shut for an instant at the start of talk
        TEST_F(FaceMorphsTest, eyelidsFlickedShutInTheTalkAreStillTheEyelids)
        {
            mData.mMorphs[sEyelids].mKeyFrames = morphKeys(
                { { 0.f, 0.f }, { 0.003f, 1.f }, { 0.003f, 0.f }, { 1.4f, 0.f }, { 1.667f, 1.f }, { 2.f, 0.f } });
            loadHead();
            mFace.set("blink", 0.45f, 0.f);
            mFace.update(0.016f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sEyelids), 0.45f);
            EXPECT_FLOAT_EQ(weightAt(2.f, sMouth), 0.f);
        }
    }
}
