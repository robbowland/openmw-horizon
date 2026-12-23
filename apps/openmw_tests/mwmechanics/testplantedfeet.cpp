#include "apps/openmw/mwmechanics/plantedfeet.hpp"

#include <gtest/gtest.h>

namespace
{
    constexpr float sFrame = 1.f / 60.f;

    float degrees(float value)
    {
        return osg::DegreesToRadians(value);
    }

    /// The feet's own turn over `frames` frames in which the body turns `rotation` a frame.
    float turnFor(MWMechanics::PlantedFeet& feet, float& legs, float rotation, int frames)
    {
        float turned = 0;
        for (int i = 0; i < frames; ++i)
            turned += feet.turn(legs, rotation, sFrame);
        return turned;
    }

    TEST(MWMechanicsPlantedFeetTest, smallTurnsLeaveTheFeetWhereTheyStand)
    {
        MWMechanics::PlantedFeet feet;
        float legs = 0;
        // exactly 0: any other turn, however small, plays the turning animation
        EXPECT_EQ(turnFor(feet, legs, degrees(1), 25), 0);
        EXPECT_NEAR(legs, degrees(25), 1e-5);
        EXPECT_EQ(turnFor(feet, legs, degrees(-1), 50), 0);
        EXPECT_NEAR(legs, degrees(-25), 1e-5);
    }

    TEST(MWMechanicsPlantedFeetTest, feetStepAfterTheBodyAndStopUnderIt)
    {
        MWMechanics::PlantedFeet feet;
        float legs = 0;
        const float turned = turnFor(feet, legs, degrees(-1), 31) + turnFor(feet, legs, 0, 30);
        EXPECT_NEAR(turned, degrees(-31), 1e-5);
        EXPECT_EQ(legs, 0);
        EXPECT_NEAR(turnFor(feet, legs, degrees(1), 10), 0, 1e-5);
    }

    TEST(MWMechanicsPlantedFeetTest, aFastTurnNeverTwistsTheBodyPastItsLimit)
    {
        MWMechanics::PlantedFeet feet;
        float legs = 0;
        for (int i = 0; i < 120; ++i)
        {
            feet.turn(legs, degrees(12), sFrame);
            EXPECT_LE(std::abs(legs), degrees(MWMechanics::PlantedFeet::sFurthest) + 1e-5);
        }
    }

    TEST(MWMechanicsPlantedFeetTest, legsTurnedByWalkingStepBack)
    {
        MWMechanics::PlantedFeet feet;
        float legs = degrees(60);
        EXPECT_NEAR(turnFor(feet, legs, 0, 60), degrees(60), 1e-5);
        EXPECT_EQ(legs, 0);
    }
}
