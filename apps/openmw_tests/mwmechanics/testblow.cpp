#include "apps/openmw/mwmechanics/blow.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace
{
    using MWMechanics::BodyPart;
    using MWMechanics::WeaponLine;

    /// Somebody facing the attacker, who stands on the negative side of the y axis. The left arm is on the right.
    const std::vector<BodyPart> sBody{
        { "Head", { 0, 0, 120 }, { 0, 0, 128 }, 8 },
        { "Chest", { 0, 0, 90 }, { 0, 0, 112 }, 12 },
        { "Left Arm", { 20, 0, 110 }, { 20, 0, 80 }, 5 },
        { "Right Arm", { -20, 0, 110 }, { -20, 0, 80 }, 5 },
        { "Left Leg", { 7, 0, 75 }, { 7, 0, 0 }, 7 },
        { "Right Leg", { -7, 0, 75 }, { -7, 0, 0 }, 7 },
    };

    /// A weapon held out towards the body, its tip that far to the right and that high.
    WeaponLine heldTo(float right, float height, float reach = 0)
    {
        return { { 0, -80, 100 }, { right, reach, height } };
    }

    TEST(MWMechanicsBlowTest, aSwingMeetsTheSideItComesFromFirst)
    {
        const std::vector<WeaponLine> path{ heldTo(80, 100), heldTo(-80, 100) };

        const auto blow = MWMechanics::findBlowSpot(path, sBody);

        ASSERT_TRUE(blow);
        EXPECT_EQ(blow->mBone, "Left Arm");
        EXPECT_NEAR(blow->mPosition.x(), 25, 1.5) << "on the outer side of the arm";
        EXPECT_LT(blow->mDirection.x(), -0.99f);
        EXPECT_NEAR(blow->mDirection.length(), 1, 1e-4);
    }

    TEST(MWMechanicsBlowTest, aBlowFromAboveMeetsTheHead)
    {
        const std::vector<WeaponLine> path{ heldTo(0, 200), heldTo(0, 40) };

        const auto blow = MWMechanics::findBlowSpot(path, sBody);

        ASSERT_TRUE(blow);
        EXPECT_EQ(blow->mBone, "Head");
        EXPECT_GT(blow->mPosition.z(), 128);
        EXPECT_LT(blow->mDirection.z(), -0.9f);
    }

    TEST(MWMechanicsBlowTest, aBlowThroughARaisedHandLandsBehindIt)
    {
        std::vector<BodyPart> guard = sBody;
        guard.push_back({ "Bip01 L Hand", { 0, -30, 100 }, { 0, -35, 100 }, 5 });
        const std::vector<WeaponLine> through{ heldTo(80, 100), heldTo(0, 100) };
        const std::vector<WeaponLine> tooShort{ heldTo(80, 100, -30), heldTo(0, 100, -30) };

        EXPECT_EQ(MWMechanics::findBlowSpot(through, guard)->mBone, "Left Arm");
        EXPECT_EQ(MWMechanics::findBlowSpot(tooShort, guard)->mBone, "Bip01 L Hand") << "it gets no further";
    }

    TEST(MWMechanicsBlowTest, aBlowThatFallsShortCountsWhereItCameClosest)
    {
        const std::vector<WeaponLine> path{ heldTo(80, 20, -40), heldTo(12, 20, -40) };

        const auto blow = MWMechanics::findBlowSpot(path, sBody);

        ASSERT_TRUE(blow);
        EXPECT_EQ(blow->mBone, "Left Leg");
        EXPECT_NEAR(blow->mPosition.z(), 20, 3);
        EXPECT_LT(blow->mPosition.y(), -5) << "on the side of the attacker";
    }

    TEST(MWMechanicsBlowTest, anArrowHasNoLength)
    {
        const osg::Vec3f start(-20, -40, 90), end(-20, 40, 90);
        const std::vector<WeaponLine> path{ { start, start }, { end, end } };

        const auto blow = MWMechanics::findBlowSpot(path, sBody);

        ASSERT_TRUE(blow);
        EXPECT_EQ(blow->mBone, "Right Arm");
        EXPECT_NEAR((blow->mPosition - osg::Vec3f(-20, -5, 90)).length(), 0, 0.1);
        EXPECT_NEAR(blow->mDirection.y(), 1, 1e-4);
    }

    TEST(MWMechanicsBlowTest, theOutstretchedFistStrikes)
    {
        const std::vector<BodyPart> attacker{
            { "Bip01 Head", { 0, -80, 120 }, { 0, -80, 128 }, 8 },
            { "Bip01 L Hand", { -10, -60, 100 }, { -10, -55, 100 }, 5 },
            { "Bip01 R Hand", { 10, -30, 105 }, { 10, -25, 105 }, 5 },
            { "Bip01 L Foot", { 0, -10, 5 }, { 0, 0, 0 }, 5 },
        };

        const auto limb = MWMechanics::findStrikingLimb(attacker, sBody);

        ASSERT_TRUE(limb);
        EXPECT_EQ(limb->mTip, osg::Vec3f(10, -25, 105));
    }

    TEST(MWMechanicsBlowTest, noBodyMeansNoSpot)
    {
        EXPECT_FALSE(MWMechanics::findBlowSpot(std::vector{ heldTo(0, 100) }, {}));
        EXPECT_FALSE(MWMechanics::findBlowSpot({}, sBody));
        EXPECT_FALSE(MWMechanics::findStrikingLimb({}, sBody));
    }
}
