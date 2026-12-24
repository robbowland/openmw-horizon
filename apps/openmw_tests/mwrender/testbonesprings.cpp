#include <apps/openmw/mwrender/bonesprings.hpp>

#include <components/misc/dampedspring.hpp>

#include <gtest/gtest.h>

#include <osg/FrameStamp>
#include <osg/Group>
#include <osg/MatrixTransform>
#include <osgUtil/UpdateVisitor>

#include <algorithm>
#include <cmath>
#include <functional>

namespace MWRender
{
    namespace
    {
        constexpr float sWalk = 150.f;

        TEST(DampedSpringStepTest, swingsAlikeAtAnyFrameRate)
        {
            const auto swing = [](int frames) {
                float offset = 10.f;
                float speed = -30.f;
                const Misc::DampedSpringStep step(2.f, 0.4f, 0.5f / frames);
                for (int i = 0; i < frames; ++i)
                    step.apply(offset, speed);
                return offset;
            };
            EXPECT_NEAR(swing(15), swing(120), 1e-3f);
        }

        TEST(DampedSpringStepTest, fullDampingNeverPassesTheMiddle)
        {
            float offset = 10.f;
            float speed = 0.f;
            const Misc::DampedSpringStep step(2.f, 1.f, 1.f / 60.f);
            for (int i = 0; i < 120; ++i)
            {
                step.apply(offset, speed);
                ASSERT_GE(offset, 0.f);
            }
            EXPECT_LT(offset, 0.01f);
        }

        /// A figure like an NPC's skeleton: the thighs hang from the lower spine, the arms from the neck.
        struct BoneSpringsTest : testing::Test
        {
            osg::ref_ptr<osg::MatrixTransform> mActor = new osg::MatrixTransform;
            osg::ref_ptr<osg::Group> mModel = new osg::Group;
            std::map<std::string, osg::ref_ptr<osg::MatrixTransform>> mBones;
            std::map<std::string, osg::Matrix> mPose;
            std::vector<FootIkController::Leg> mLegs;
            osg::ref_ptr<BoneSprings> mSprings = new BoneSprings;
            osg::ref_ptr<osg::FrameStamp> mStamp = new osg::FrameStamp;
            osgUtil::UpdateVisitor mVisitor;
            double mTime = 1.0;
            osg::Vec3d mPosition{ 200000.0, -90000.0, 500.0 };

            BoneSpringsTest()
            {
                mActor->addChild(mModel);
                addBone("bip01", mModel, osg::Vec3f(0.f, 0.f, 76.f));
                addBone("bip01 pelvis", mBones["bip01"], osg::Vec3f());
                addBone("bip01 spine", mBones["bip01 pelvis"], osg::Vec3f(0.f, 0.f, 8.f));
                addBone("bip01 spine1", mBones["bip01 spine"], osg::Vec3f(0.f, 0.f, 20.f));
                addBone("bip01 head", mBones["bip01 spine1"], osg::Vec3f(0.f, 0.f, 15.f));
                for (const float side : { -1.f, 1.f })
                {
                    const std::string name = side < 0.f ? "bip01 l " : "bip01 r ";
                    addBone(name + "thigh", mBones["bip01 spine"], osg::Vec3f(6.f * side, 0.f, -8.f));
                    addBone(name + "calf", mBones[name + "thigh"], osg::Vec3f(0.f, 6.f, -31.f));
                    addBone(name + "foot", mBones[name + "calf"], osg::Vec3f(0.f, -8.f, -36.f));
                    addBone(name + "upperarm", mBones["bip01 spine1"], osg::Vec3f(12.f * side, 0.f, 10.f));
                    addBone(name + "forearm", mBones[name + "upperarm"], osg::Vec3f(0.f, -4.f, -17.f));
                    addBone(name + "hand", mBones[name + "forearm"], osg::Vec3f(-6.f * side, 14.f, -4.f));
                    FootIkController::Leg& leg = mLegs.emplace_back();
                    leg.mThigh = mBones[name + "thigh"];
                    leg.mCalf = mBones[name + "calf"];
                    leg.mFoot = mBones[name + "foot"];
                }
                mBones["bip01"]->addUpdateCallback(mSprings);
                mVisitor.setFrameStamp(mStamp);
            }

            void addBone(const std::string& name, osg::Group* parent, const osg::Vec3f& at)
            {
                mPose[name] = osg::Matrix::translate(at);
                mBones[name] = new osg::MatrixTransform(mPose[name]);
                parent->addChild(mBones[name]);
            }

            void bind()
            {
                std::map<std::string, BoneSprings::Bone> bones;
                for (const std::string& name : mSprings->getBones())
                    bones[name] = BoneSprings::Bone{ mBones.at(name), 0 };
                mSprings->bind(mModel, mBones.at("bip01"), bones, mLegs);
            }

            void setSpring(const std::string& bone, const BoneSpring& spring)
            {
                mSprings->setSpring(bone, spring);
                bind();
            }

            /// Moves the actor at a velocity, facing `facing`, for some seconds, and shows a frame each time.
            void move(const osg::Vec3f& velocity, float seconds, float frame = 1.f / 60.f,
                const std::function<void()>& each = {})
            {
                for (int left = static_cast<int>(std::lround(seconds / frame)); left > 0; --left)
                {
                    mTime += frame;
                    mPosition += velocity * frame;
                    mSprings->setWalk(osg::Vec2f(velocity.x(), velocity.y()));
                    mActor->setMatrix(osg::Matrix::translate(mPosition));
                    mStamp->setSimulationTime(mTime);
                    mActor->accept(mVisitor);
                    if (each)
                        each();
                }
            }

            osg::Vec3f place(const std::string& bone) const
            {
                return FootIkController::modelMatrix(mBones.at(bone), mModel).getTrans();
            }

            void expectPose(float tolerance)
            {
                for (const auto& [name, matrix] : mPose)
                    for (int i = 0; i < 16; ++i)
                        EXPECT_NEAR(mBones[name]->getMatrix().ptr()[i], matrix.ptr()[i], tolerance) << name;
            }
        };

        BoneSpring makeTrunk()
        {
            BoneSpring spring;
            spring.mFollowsBone = false;
            spring.mLag = 0.f;
            spring.mLean = 0.3f;
            return spring;
        }

        TEST_F(BoneSpringsTest, leavesThePoseAloneAtSteadySpeed)
        {
            setSpring("bip01 spine", makeTrunk());
            move(osg::Vec3f(0.f, sWalk, 0.f), 3.f);
            expectPose(1e-3f);
        }

        TEST_F(BoneSpringsTest, leansTheWayItSpeedsUpThenComesBackToThePose)
        {
            setSpring("bip01 spine", makeTrunk());
            const float upright = place("bip01 head").y();
            move(osg::Vec3f(), 0.5f);
            move(osg::Vec3f(0.f, sWalk, 0.f), 0.15f);
            EXPECT_GT(place("bip01 head").y(), upright + 1.f);
            move(osg::Vec3f(0.f, sWalk, 0.f), 3.f);
            EXPECT_NEAR(place("bip01 head").y(), upright, 0.01f);
            move(osg::Vec3f(), 0.15f);
            EXPECT_LT(place("bip01 head").y(), upright - 1.f);
            move(osg::Vec3f(), 4.f);
            expectPose(0.f);
        }

        TEST_F(BoneSpringsTest, surgeOfEachStepIsNoStart)
        {
            BoneSpring trunk = makeTrunk();
            setSpring("bip01 spine", trunk);
            move(osg::Vec3f(0.f, sWalk, 0.f), 2.f);
            const float upright = place("bip01 head").y();
            for (int i = 0; i < 120; ++i)
            {
                mPosition.y() += std::sin(i * 0.2) * 1.5;
                move(osg::Vec3f(0.f, sWalk, 0.f), 1.f / 60.f);
                ASSERT_NEAR(place("bip01 head").y(), upright, 0.01f);
            }
        }

        TEST_F(BoneSpringsTest, whatLagsIsLeftBehindAndSwingsPast)
        {
            BoneSpring arm;
            arm.mFollowsBone = false;
            arm.mDamping = 0.3f;
            arm.mLimit = 1.f;
            setSpring("bip01 r upperarm", arm);
            const float hanging = place("bip01 r forearm").y();
            move(osg::Vec3f(), 0.5f);
            float hindmost = hanging;
            float foremost = hanging;
            move(osg::Vec3f(0.f, sWalk, 0.f), 1.f, 1.f / 60.f, [&] {
                hindmost = std::min(hindmost, place("bip01 r forearm").y());
                foremost = std::max(foremost, place("bip01 r forearm").y());
            });
            EXPECT_LT(hindmost, hanging - 3.f);
            EXPECT_GT(foremost, hanging + 0.5f);
        }

        TEST_F(BoneSpringsTest, swingsAlikeAtAnyFrameRate)
        {
            const auto swing = [&](float frame) {
                mSprings->setSpring("bip01 r upperarm", std::nullopt);
                move(osg::Vec3f(), 4.f);
                BoneSpring arm;
                arm.mFollowsBone = false;
                setSpring("bip01 r upperarm", arm);
                move(osg::Vec3f(), 0.5f, frame);
                move(osg::Vec3f(0.f, sWalk, 0.f), 0.2f, frame);
                return place("bip01 r forearm").y();
            };
            EXPECT_NEAR(swing(1.f / 30.f), swing(1.f / 120.f), 0.35f);
        }

        TEST_F(BoneSpringsTest, feetStayWhereTheyWere)
        {
            BoneSpring hips;
            hips.mFollowsBone = false;
            hips.mLag = 0.3f;
            hips.mLean = 0.05f;
            hips.mShift = 8.f;
            hips.mLimit = 0.f;
            mSprings->setSpring("bip01 pelvis", hips);
            setSpring("bip01 spine", makeTrunk());
            const osg::Vec3f left = place("bip01 l foot");
            const osg::Vec3f right = place("bip01 r foot");
            float moved = 0.f;
            const auto check = [&] {
                moved = std::max(moved, (place("bip01 pelvis") - osg::Vec3f(0.f, 0.f, 76.f)).length());
                EXPECT_LT((place("bip01 l foot") - left).length(), 0.1f);
                EXPECT_LT((place("bip01 r foot") - right).length(), 0.1f);
            };
            move(osg::Vec3f(), 0.5f);
            move(osg::Vec3f(0.f, 3.f * sWalk, 0.f), 1.f, 1.f / 60.f, check);
            move(osg::Vec3f(-sWalk, 0.f, 0.f), 1.f, 1.f / 60.f, check);
            EXPECT_GT(moved, 1.f);
        }

        TEST_F(BoneSpringsTest, landingSinksIntoTheKneesAndStairsDoNot)
        {
            BoneSpring hips;
            hips.mFollowsBone = false;
            hips.mLag = 0.f;
            hips.mSink = 0.3f;
            hips.mShift = 12.f;
            hips.mLimit = 0.f;
            setSpring("bip01 pelvis", hips);
            const float foot = place("bip01 l foot").z();
            float lowest = 76.f;
            const auto check = [&] { lowest = std::min(lowest, place("bip01 pelvis").z()); };
            move(osg::Vec3f(), 0.5f);
            for (int step = 0; step < 4; ++step) // up a stair a quarter second
            {
                move(osg::Vec3f(0.f, sWalk, 960.f), 1.f / 60.f, 1.f / 60.f, check);
                move(osg::Vec3f(0.f, sWalk, 0.f), 0.25f, 1.f / 60.f, check);
            }
            EXPECT_GT(lowest, 75.9f);
            mSprings->setPlace(true, false);
            move(osg::Vec3f(0.f, 0.f, -600.f), 0.5f);
            mSprings->setPlace(true, true);
            lowest = 76.f;
            move(osg::Vec3f(), 1.f, 1.f / 60.f, check);
            EXPECT_LT(lowest, 72.f);
            EXPECT_NEAR(place("bip01 l foot").z(), foot, 0.1f);
        }

        TEST_F(BoneSpringsTest, headStaysLevel)
        {
            setSpring("bip01 spine", makeTrunk());
            BoneSpring head = makeTrunk();
            head.mLean = 0.f;
            head.mLevel = 1.f;
            setSpring("bip01 head", head);
            move(osg::Vec3f(), 0.5f);
            move(osg::Vec3f(0.f, sWalk, 0.f), 0.15f);
            const osg::Matrix shown = FootIkController::modelMatrix(mBones["bip01 head"], mModel);
            EXPECT_NEAR(shown(2, 2), 1.0, 1e-5);
            const osg::Matrix chest = FootIkController::modelMatrix(mBones["bip01 spine1"], mModel);
            EXPECT_LT(chest(2, 2), 0.9995);
        }

        TEST_F(BoneSpringsTest, gripsStayTogether)
        {
            BoneSpring arm;
            arm.mFollowsBone = false;
            mSprings->setSpring("bip01 r upperarm", arm);
            BoneSpring hand;
            hand.mLag = 0.f;
            hand.mGrips = "bip01 r hand";
            setSpring("bip01 l hand", hand);
            const osg::Vec3f haft = place("bip01 l hand") - place("bip01 r hand");
            move(osg::Vec3f(), 0.5f);
            float swung = 0.f;
            const float hanging = place("bip01 r hand").y();
            move(osg::Vec3f(0.f, sWalk, 0.f), 1.f, 1.f / 60.f, [&] {
                swung = std::max(swung, std::abs(place("bip01 r hand").y() - hanging));
                EXPECT_NEAR((place("bip01 l hand") - place("bip01 r hand")).length(), haft.length(), 0.3f);
            });
            EXPECT_GT(swung, 2.f);
        }

        TEST_F(BoneSpringsTest, elbowBendsOneWayAndNeverPastStraight)
        {
            const osg::Vec3f hinge(1.f, 0.f, 0.f);
            const osg::Matrix bent = osg::Matrix::rotate(0.3, hinge) * mPose["bip01 l forearm"];
            mBones["bip01 l forearm"]->setMatrix(bent);
            BoneSpring spring;
            spring.mHinge = hinge;
            spring.mLimit = 1.f;
            setSpring("bip01 l forearm", spring);
            move(osg::Vec3f(), 0.2f);
            for (const float way : { -1.f, 1.f })
            {
                float least = 1.f;
                float most = 0.f;
                mSprings->turnBone("bip01 l forearm", osg::Vec3f(20.f * way, 9.f, -7.f));
                move(osg::Vec3f(), 1.f, 1.f / 60.f, [&] {
                    double angle;
                    osg::Vec3d axis;
                    mBones["bip01 l forearm"]->getMatrix().getRotate().getRotate(angle, axis);
                    EXPECT_NEAR(axis * osg::Vec3d(hinge), 1.0, 1e-3);
                    least = std::min(least, static_cast<float>(angle));
                    most = std::max(most, static_cast<float>(angle));
                });
                EXPECT_GT(least, 0.05f);
                EXPECT_GT(way < 0.f ? 0.3f - least : most - 0.3f, 0.15f);
            }
        }

        TEST_F(BoneSpringsTest, struckPlaceStartsWithThePushedVelocity)
        {
            BoneSpring trunk = makeTrunk();
            trunk.mLimit = 1.f;
            mSprings->setSpring("bip01 spine", trunk);
            setSpring("bip01 spine1", trunk);
            move(osg::Vec3f(), 0.5f);
            const osg::Vec3f before = place("bip01 head");
            mSprings->push(osg::Vec3f(0.f, -120.f, 0.f), osg::Vec3f(mPosition) + before);
            move(osg::Vec3f(), 1.f / 240.f, 1.f / 240.f);
            EXPECT_NEAR(place("bip01 head").y() - before.y(), -0.5f, 0.05f);
            move(osg::Vec3f(), 4.f);
            expectPose(0.f);
        }

        TEST_F(BoneSpringsTest, blowOnOneShoulderTwistsTheTrunk)
        {
            mSprings->setSpring("bip01 spine", makeTrunk());
            setSpring("bip01 spine1", makeTrunk());
            move(osg::Vec3f(), 0.5f);
            const osg::Vec3f struck = place("bip01 r upperarm");
            const osg::Vec3f other = place("bip01 l upperarm");
            mSprings->push(osg::Vec3f(0.f, -200.f, 0.f), osg::Vec3f(mPosition) + struck);
            move(osg::Vec3f(), 0.05f);
            EXPECT_LT(place("bip01 r upperarm").y(), struck.y() - 2.f);
            EXPECT_GT(place("bip01 l upperarm").y(), other.y());
        }

        TEST_F(BoneSpringsTest, lentSpringGoesOnceSettled)
        {
            mSprings->lendSpring("bip01 head");
            bind();
            move(osg::Vec3f(), 0.2f);
            mSprings->lendSpring("bip01 head");
            bind();
            mSprings->turnBone("bip01 head", osg::Vec3f(0.f, 0.f, 3.f));
            move(osg::Vec3f(), 0.05f);
            EXPECT_TRUE(mSprings->isNeeded());
            EXPECT_NE(mBones["bip01 head"]->getMatrix(), mPose["bip01 head"]);
            move(osg::Vec3f(), 4.f);
            EXPECT_FALSE(mSprings->isNeeded());
            expectPose(0.f);
        }

        TEST_F(BoneSpringsTest, shiftedBodyKeepsItsFeet)
        {
            mSprings->shiftBody(osg::Vec3f(3.f, 0.f, -5.f), 0.4f);
            bind();
            const osg::Vec3f foot = place("bip01 r foot");
            move(osg::Vec3f(), 1.f);
            EXPECT_LT((place("bip01 pelvis") - osg::Vec3f(3.f, 0.f, 71.f)).length(), 0.05f);
            EXPECT_LT((place("bip01 r foot") - foot).length(), 0.1f);
            mSprings->shiftBody(osg::Vec3f(), 0.4f);
            move(osg::Vec3f(), 2.f);
            expectPose(0.f);
        }
    }
}
