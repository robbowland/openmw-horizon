#include <apps/openmw/mwrender/handiksolver.hpp>

#include <gtest/gtest.h>

#include <cmath>

namespace MWRender::HandIk
{
    namespace
    {
        const osg::Vec3f sPalm(4.f, 1.2f, 0.f);

        /// An arm of the pack's skeletons (18.01 and 16.94 units) hanging at rest, or raised: `upper` is the way the
        /// upper arm points, the elbow bent by `flex` degrees about the axis `hinge`.
        Arm makeArm(bool left, float flex = 15.f, const osg::Vec3f& upper = osg::Vec3f(0.f, 0.f, -1.f),
            const osg::Vec3f& hinge = osg::Vec3f(-1.f, 0.f, 0.f))
        {
            Arm arm;
            arm.mLeft = left;
            arm.mUpperArm = axes(normalized(upper), hinge);
            arm.mForearm = osg::Quat(-flex * sDegree, osg::Vec3f(0.f, 0.f, 1.f)) * arm.mUpperArm;
            arm.mHand = osg::Quat((left ? -90.f : 90.f) * sDegree, osg::Vec3f(1.f, 0.f, 0.f)) * arm.mForearm;
            arm.mShoulder = osg::Vec3f(left ? -10.85f : 10.85f, 2.f, 110.05f);
            arm.mElbow = arm.mShoulder + arm.mUpperArm * osg::Vec3f(18.01f, 0.f, 0.f);
            arm.mWrist = arm.mElbow + arm.mForearm * osg::Vec3f(16.94f, 0.f, 0.f);
            return arm;
        }

        Arm reach(const Arm& arm, const Target& target, float weight = 1.f)
        {
            const Shape from = shapeOf(arm);
            return build(arm, from, mix(arm.mShoulder, from, aim(arm, from, target).mShape, weight));
        }

        float miss(const Arm& arm, const Target& target)
        {
            return (arm.mWrist + arm.mHand * target.mTouch - target.mPosition).length();
        }

        void expectWhole(const Arm& arm)
        {
            EXPECT_NEAR((arm.mElbow - arm.mShoulder).length(), 18.01f, 0.01f);
            EXPECT_NEAR((arm.mWrist - arm.mElbow).length(), 16.94f, 0.01f);
            const osg::Vec3f forearm = normalized(arm.mWrist - arm.mElbow);
            EXPECT_NEAR(forearm * (arm.mForearm * osg::Vec3f(1.f, 0.f, 0.f)), 1.f, 1e-3f);
            // the elbow bends about the upper arm's z alone
            EXPECT_NEAR(forearm * (arm.mUpperArm * osg::Vec3f(0.f, 0.f, 1.f)), 0.f, 0.02f);
        }

        Target makeTarget(const osg::Vec3f& position, const osg::Vec3f& normal)
        {
            Target target;
            target.mPosition = position;
            target.mNormal = normal;
            target.mTouch = sPalm;
            return target;
        }

        TEST(HandIkSolverTest, shapeShouldGiveBackTheSameArm)
        {
            for (const bool left : { true, false })
            {
                const Arm arm = makeArm(left, 40.f, osg::Vec3f(left ? -0.4f : 0.4f, 0.5f, -1.f));
                const Shape shape = shapeOf(arm);
                const Arm same = build(arm, shape, shape);
                EXPECT_LT((same.mElbow - arm.mElbow).length(), 0.01f);
                EXPECT_LT((same.mWrist - arm.mWrist).length(), 0.01f);
                for (const osg::Vec3f& axis : { osg::Vec3f(1.f, 0.f, 0.f), osg::Vec3f(0.f, 1.f, 0.f) })
                {
                    EXPECT_LT((same.mUpperArm * axis - arm.mUpperArm * axis).length(), 1e-3f);
                    EXPECT_LT((same.mHand * axis - arm.mHand * axis).length(), 1e-3f);
                }
            }
        }

        TEST(HandIkSolverTest, palmShouldLieOnSurfacesWithinReach)
        {
            for (const bool left : { true, false })
            {
                const float side = left ? -1.f : 1.f;
                const Arm arm = makeArm(left);
                const Target targets[] = {
                    makeTarget(osg::Vec3f(12.f * side, 28.f, 108.f), osg::Vec3f(0.f, -1.f, 0.f)), // a wall ahead
                    makeTarget(osg::Vec3f(24.f * side, 14.f, 86.f), osg::Vec3f(0.f, 0.f, 1.f)), // a rail
                    makeTarget(osg::Vec3f(8.f * side, 14.f, 132.f), osg::Vec3f(0.f, 0.f, -1.f)), // a low beam
                };
                for (const Target& target : targets)
                {
                    const Arm posed = reach(arm, target);
                    expectWhole(posed);
                    EXPECT_LT(miss(posed, target), 0.15f) << target.mPosition.x() << " " << target.mPosition.y();
                    const float flat = posed.mHand * osg::Vec3f(0.f, -1.f, 0.f) * *target.mNormal;
                    EXPECT_GT(flat, std::cos(30.f * sDegree)) << target.mPosition.x() << " " << target.mPosition.y();
                }
            }
        }

        TEST(HandIkSolverTest, handThatCannotLieFlatShouldTouchWithItsFingertips)
        {
            for (const bool left : { true, false })
            {
                // a wall beside the body: no forearm turns the palm out that far
                const float side = left ? -1.f : 1.f;
                Target target = makeTarget(osg::Vec3f(30.f * side, 14.f, 104.f), osg::Vec3f(-side, 0.f, 0.f));
                target.mFingertips = osg::Vec3f(15.f, 1.9f, 0.f);
                const Arm posed = reach(makeArm(left), target);
                expectWhole(posed);
                const auto above = [&](const osg::Vec3f& part) {
                    return (posed.mWrist + posed.mHand * part - target.mPosition) * *target.mNormal;
                };
                EXPECT_NEAR(above(*target.mFingertips), 0.f, 0.15f);
                EXPECT_GT(above(target.mTouch), 1.f);
            }
        }

        TEST(HandIkSolverTest, fingersShouldTouchAWallBesideWithThePalmTurnedAsAsked)
        {
            for (const float side : { -1.f, 1.f })
            {
                Target target = makeTarget(osg::Vec3f(30.f * side, 36.f, 104.f), osg::Vec3f(-side, 0.f, 0.f));
                target.mTouch = osg::Vec3f(15.f, 1.9f, 0.f);
                target.mPalm = normalized(osg::Vec3f(0.65f * side, 0.3f, -0.65f));
                target.mFingers = normalized(osg::Vec3f(0.3f * side, 0.7f, 0.65f));
                const Arm posed = reach(makeArm(side < 0.f), target);
                expectWhole(posed);
                EXPECT_LT(miss(posed, target), 0.15f);
                EXPECT_GT(posed.mHand * osg::Vec3f(0.f, 1.f, 0.f) * *target.mPalm, std::cos(30.f * sDegree));
                EXPECT_GT(posed.mHand * osg::Vec3f(1.f, 0.f, 0.f) * *target.mFingers, std::cos(30.f * sDegree));
            }
        }

        TEST(HandIkSolverTest, slidingHandShouldStayOnItsSurfaceWithinReach)
        {
            const Arm arm = makeArm(false);
            // a wall beside him, touched too far ahead
            Target target = makeTarget(osg::Vec3f(34.f, 60.f, 100.f), osg::Vec3f(-1.f, 0.f, 0.f));
            target.mNearest = osg::Vec3f(34.f, 2.f, 110.f);
            const Goal goal = aim(arm, shapeOf(arm), target);
            const Arm posed = reach(arm, target);
            expectWhole(posed);
            EXPECT_LT(goal.mStretch, 0.96f);
            EXPECT_NEAR(goal.mPlace.x(), 34.f, 1e-3f);
            EXPECT_GT(goal.mPlace.y(), 20.f);
            EXPECT_LT((posed.mWrist + posed.mHand * target.mTouch - goal.mPlace).length(), 0.3f);
            // one within reach is left where it is
            target.mPosition = osg::Vec3f(34.f, 20.f, 104.f);
            EXPECT_LT(miss(reach(arm, target), target), 0.15f);
        }

        TEST(HandIkSolverTest, elbowShouldHangBelowAReachingArm)
        {
            Target target;
            target.mPosition = osg::Vec3f(-12.f, 28.f, 108.f);
            const Arm posed = reach(makeArm(true), target);
            const osg::Vec3f middle = (posed.mShoulder + posed.mWrist) * 0.5f;
            EXPECT_LT(posed.mElbow.z(), middle.z() - 2.f);
            EXPECT_LT(posed.mElbow.x(), middle.x() + 0.5f);
        }

        TEST(HandIkSolverTest, armShouldNeverLockWhenTheTargetIsTooFar)
        {
            const Arm arm = makeArm(false);
            Target target;
            target.mPosition = osg::Vec3f(20.f, 90.f, 110.f);
            const Goal goal = aim(arm, shapeOf(arm), target);
            EXPECT_GT(goal.mStretch, 2.f);
            const float reached = (goal.mShape.mWrist - arm.mShoulder).length();
            EXPECT_GT(reached, 0.97f * 34.95f);
            EXPECT_LT(reached, 34.95f);
            // seen from the eyes, the bent arm's hand is on the target
            target.mEye = osg::Vec3f(0.f, 8.f, 122.f);
            const Arm posed = reach(arm, target);
            expectWhole(posed);
            EXPECT_LT((posed.mWrist - arm.mShoulder).length(), 0.9f * 34.95f);
            const osg::Vec3f sight = normalized(target.mPosition - *target.mEye);
            EXPECT_GT(normalized(posed.mWrist - *target.mEye) * sight, std::cos(1.f * sDegree));
        }

        TEST(HandIkSolverTest, farReachShouldBringTheShoulderAlong)
        {
            for (const float out : { -1.f, 1.f })
            {
                const osg::Vec3f collar(8.55f * out, 0.f, -4.25f);
                const auto comes = [&](const osg::Vec3f& way, float stretch) {
                    return turnOf(shrug(collar, normalized(way), stretch)) * collar - collar;
                };
                // along a wall beside him, up to a shelf, and to something low before him
                for (const osg::Vec3f& way : { osg::Vec3f(0.5f * out, 0.85f, -0.16f),
                         osg::Vec3f(0.2f * out, 0.5f, 0.8f), osg::Vec3f(0.1f * out, 0.7f, -0.7f) })
                {
                    EXPECT_LT(comes(way, 0.7f).length(), 0.01f);
                    const osg::Vec3f far = comes(way, 1.1f);
                    EXPECT_GT(far * normalized(way), 1.5f);
                    EXPECT_LT(far.length(), 4.1f);
                    EXPECT_NEAR((collar + far).length(), collar.length(), 0.001f);
                    EXPECT_GT(far.z(), -1.5f);
                }
            }
        }

        TEST(HandIkSolverTest, bothArmsShouldMirror)
        {
            const Target left = makeTarget(osg::Vec3f(-22.f, 20.f, 96.f), normalized(osg::Vec3f(0.6f, -0.8f, 0.3f)));
            const Target right = makeTarget(osg::Vec3f(22.f, 20.f, 96.f), normalized(osg::Vec3f(-0.6f, -0.8f, 0.3f)));
            const Arm a = reach(makeArm(true), left);
            const Arm b = reach(makeArm(false), right);
            EXPECT_NEAR(a.mElbow.x(), -b.mElbow.x(), 0.05f);
            EXPECT_NEAR(a.mElbow.y(), b.mElbow.y(), 0.05f);
            EXPECT_NEAR(a.mElbow.z(), b.mElbow.z(), 0.05f);
            EXPECT_NEAR(a.mWrist.x(), -b.mWrist.x(), 0.05f);
        }

        /// The furthest the elbow, or a point a hand's length out along the fingers, moves in one step.
        float greatestStep(const std::vector<Arm>& arms)
        {
            float greatest = 0.f;
            for (std::size_t i = 1; i < arms.size(); ++i)
            {
                const auto tip = [](const Arm& arm) { return arm.mWrist + arm.mHand * osg::Vec3f(12.f, 0.f, 0.f); };
                greatest = std::max({ greatest, (arms[i].mElbow - arms[i - 1].mElbow).length(),
                    (tip(arms[i]) - tip(arms[i - 1])).length() });
            }
            return greatest;
        }

        TEST(HandIkSolverTest, armShouldMoveSmoothlyWithItsTarget)
        {
            const Arm arm = makeArm(true);
            // walking past a wall beside: 90 units of it go by, from out of reach ahead to out of reach behind
            std::vector<Arm> wall;
            std::vector<Arm> rail;
            for (float y = 40.f; y > -20.f; y -= 0.5f)
            {
                wall.push_back(reach(arm, makeTarget(osg::Vec3f(-31.f, y, 106.f), osg::Vec3f(1.f, 0.f, 0.f))));
                rail.push_back(reach(arm, makeTarget(osg::Vec3f(-25.f, y, 88.f), osg::Vec3f(0.f, 0.f, 1.f))));
            }
            EXPECT_LT(greatestStep(wall), 2.f);
            EXPECT_LT(greatestStep(rail), 2.f);
        }

        TEST(HandIkSolverTest, armShouldComeSmoothlyFromTheAnimation)
        {
            for (const Target& target : { makeTarget(osg::Vec3f(-14.f, 30.f, 112.f), osg::Vec3f(0.f, -1.f, 0.f)),
                     makeTarget(osg::Vec3f(-30.f, 10.f, 104.f), osg::Vec3f(1.f, 0.f, 0.f)),
                     makeTarget(osg::Vec3f(-6.f, 12.f, 136.f), osg::Vec3f(0.f, 0.f, -1.f)) })
            {
                std::vector<Arm> arms;
                for (int i = 0; i <= 100; ++i)
                {
                    arms.push_back(reach(makeArm(true), target, static_cast<float>(i) / 100.f));
                    expectWhole(arms.back());
                }
                EXPECT_LT(greatestStep(arms), 2.f);
            }
        }
    }
}
